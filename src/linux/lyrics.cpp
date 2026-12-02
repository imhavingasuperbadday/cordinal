// Real-time lyrics panel on Linux (View > Lyrics panel, Ctrl+L), matching Windows app_lyrics.cpp:
// beside the track list (or expanded to fill the main view), the playing song's lyrics from a
// sibling .lrc file or embedded tags (including ID3v2 SYLT / Vorbis SYNCEDLYRICS). Timed lyrics
// (standard LRC and Enhanced LRC <mm:ss.xx> word timing) follow playback smoothly with word-by-word
// sweep, active line progress, instrumental break dots, live timing adjustment, and click-to-seek.
// When local lyrics are missing or plain and an online source is on (Preferences > Online), the
// worker checks LrcLib (exact lookup + search fallback) and lyrics.ovh (metadata_fetch.h).
#include "cue.h"
#include "draw.h"
#include "lyrics.h"
#include "metadata_fetch.h"
#include "search_online_ui.h"
#include "tags.h"
#include "tagwriter.h"
#include "ui_internal.h"

#include <chrono>
#include <cmath>
#include <thread>

namespace lx {
namespace {

constexpr double kLeadSec = 0.08;

struct RowSpan {
    uint32_t start = 0, len = 0;  // UTF-8 byte range inside lyrics::Line::text
    float y = 0, height = 0, width = 0;
};

struct VisualLine {
    uint32_t rowStart = 0, rowCount = 0;
    float top = 0, height = 0, breakTop = 0;
    bool breakAbove = false;
};

struct Loaded {
    TrackId id;
    uint64_t generation;
    lyrics::Document doc;
    std::string source;   // host fetched lyrics came from; empty for local
    std::string fetched;  // fetched lyrics as received, for saving
};

struct Panel {
    TrackId loadedFor = kNone, requested = kNone;
    bool loading = false, userScrolled = false, stopping = false, expanded = false;
    uint64_t generation = 0;
    std::thread worker;

    lyrics::Document doc;
    std::vector<VisualLine> visual;
    std::vector<RowSpan> allRows;
    float layoutWidth = -1, layoutColX = 0, layoutColW = 0, contentHeight = 0;
    bool layoutLarge = false;
    float scroll = 0, target = 0;
    double userOffset = 0;
    std::vector<std::pair<TrackId, double>> trackOffsets;
    lyrics::LiveState live{};
    double lastEffectivePos = 0;
    std::chrono::steady_clock::time_point lastAnim{};

    Rect area{}, body{};
    Rect rcExpand{}, rcMinus{}, rcOffset{}, rcPlus{}, rcFollow{};
    std::shared_ptr<online::Cancel> cancel;
    std::string source, fetched;
} p;

double FindTrackOffset(TrackId id) {
    for (const auto& kv : p.trackOffsets)
        if (kv.first == id) return kv.second;
    return 0.0;
}

void StoreTrackOffset(TrackId id, double val) {
    for (size_t i = 0; i < p.trackOffsets.size(); ++i) {
        if (p.trackOffsets[i].first == id) {
            if (val == 0.0) p.trackOffsets.erase(p.trackOffsets.begin() + (ptrdiff_t)i);
            else p.trackOffsets[i].second = val;
            return;
        }
    }
    if (val != 0.0) p.trackOffsets.emplace_back(id, val);
}

std::string ReadTextFile(const std::wstring& path) {
    std::string bytes;
    if (FILE* f = fopen(compat::Narrow(path.c_str()).c_str(), "rb")) {
        char buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && bytes.size() < (1 << 20)) bytes.append(buf, n);
        fclose(f);
    }
    if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);
    return bytes;
}

void BuildVisualLines() {
    p.visual.clear();
    p.allRows.clear();
    p.visual.reserve(p.doc.lines.size());
    int lastVocal = -1;
    for (size_t i = 0; i < p.doc.lines.size(); ++i) {
        const lyrics::Line& src = p.doc.lines[i];
        VisualLine vl;
        if (p.doc.synced && !src.instrumental) {
            if (lastVocal < 0) {
                if (src.time >= 2.0) vl.breakAbove = true;
            } else {
                const double gap = src.time - p.doc.lines[lastVocal].time;
                bool hadExplicitBreak = false;
                for (int k = lastVocal + 1; k < (int)i; ++k)
                    if (p.doc.lines[k].instrumental && src.time - p.doc.lines[k].time >= 2.0) hadExplicitBreak = true;
                if (hadExplicitBreak || gap >= 12.0) vl.breakAbove = true;
            }
            lastVocal = (int)i;
        }
        p.visual.push_back(std::move(vl));
    }
    p.layoutWidth = -1;
}

void Load(TrackId id, std::wstring path, uint64_t generation, online::LyricsQuery query,
          std::shared_ptr<online::Cancel> cancel) {
    auto* out = new Loaded{id, generation, {}, {}, {}};
    std::wstring audio = AudioFileOf(path);
    size_t dot = audio.find_last_of(L'.'), slash = audio.find_last_of(L'/');
    std::string localText;
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash))
        localText = ReadTextFile(audio.substr(0, dot) + L".lrc");
    if (localText.empty()) ReadLyrics(path, localText);

    lyrics::Document localDoc = localText.empty() ? lyrics::Document{} : lyrics::Parse(localText);

    if ((localDoc.Empty() || !localDoc.synced) && cancel) {
        online::LyricsFound found;
        if (online::FetchLyrics(query, *cancel, found)) {
            lyrics::Document onlineDoc = lyrics::Parse(found.text);
            if (localDoc.Empty() || onlineDoc.synced) {
                out->doc = std::move(onlineDoc);
                out->source = Utf8(online::LyricsSourceHost(found.source));
                out->fetched = std::move(found.text);
            }
        }
    }
    if (out->doc.Empty() && !localDoc.Empty()) out->doc = std::move(localDoc);

    if (!PostMessageW(nullptr, WM_APP_LYRICS, 0, (LPARAM)out)) delete out;
}

void StartLoad() {
    if (p.loading || p.stopping || !LyricsShown() || p.requested == kNone || !g_lib.Contains(p.requested)) return;
    p.loading = true;
    const Track& t = g_lib[p.requested];
    online::LyricsQuery query{ToUtf8(g_lib.Str(t.artist ? t.artist : t.albumArtist)), ToUtf8(g_lib.Str(t.album)),
                              ToUtf8(g_lib.Str(t.title)), (t.durationMs + 500) / 1000};
    p.cancel = online::AnyLyricsSource() ? std::make_shared<online::Cancel>() : nullptr;
    p.worker = std::thread(Load, p.requested, g_lib.Path(p.requested), p.generation, std::move(query), p.cancel);
}

void CancelFetch() {
    if (p.cancel) p.cancel->Stop();
    p.source.clear();
    p.fetched.clear();
}

float HeaderHeight() { return S(50); }
float BodyHeight() { return std::max(0.0f, p.body.h); }

Font SyncFont(bool large) { return large ? Font::Heading : Font::Title; }
Font PlainFont() { return Font::Normal; }

// Greedy word-wrap tracking exact UTF-8 byte spans for pixel-accurate karaoke word sweep.
void LayoutLyrics(float width) {
    const bool large = p.expanded && width >= S(500);
    if (width == p.layoutWidth && large == p.layoutLarge) return;
    p.layoutWidth = width;
    p.layoutLarge = large;
    p.allRows.clear();

    const float pad = S(large ? 28 : 16);
    const float avail = std::max(S(60), width - 2 * pad);
    const float maxCol = large ? std::min(avail, S(680)) : avail;
    p.layoutColW = maxCol;
    p.layoutColX = pad + (avail - maxCol) / 2;

    Font font = p.doc.synced ? SyncFont(large) : PlainFont();
    const float rowH = LineHeight(font) + S(p.doc.synced ? (large ? 5 : 4) : 2);
    const float textW = std::max(S(40), p.doc.synced ? maxCol - S(22) : maxCol);
    const float lineGap = p.doc.synced ? S(large ? 18 : 14) : S(4);
    const float breakSpace = S(large ? 36 : 30);

    float y = 0;
    for (size_t i = 0; i < p.visual.size(); ++i) {
        VisualLine& vl = p.visual[i];
        vl.rowStart = (uint32_t)p.allRows.size();
        vl.rowCount = 0;
        const std::string_view text = p.doc.LineText(i);
        if (p.doc.lines[i].instrumental) {
            vl.top = y;
            vl.height = 0;
            continue;
        }
        if (vl.breakAbove) {
            vl.breakTop = y;
            y += breakSpace;
        }
        vl.top = y;
        if (text.empty()) {
            p.allRows.push_back({0, 0, 0, rowH, 0});
            vl.rowCount = 1;
            vl.height = rowH;
            y += rowH + lineGap;
            continue;
        }
        float ry = 0;
        size_t pos = 0;
        const size_t n = text.size();
        while (pos < n) {
            while (pos < n && text[pos] == ' ' && vl.rowCount > 0) ++pos;
            if (pos >= n) break;
            size_t lineStart = pos, bestEnd = pos, scan = pos;
            float bestW = 0;
            while (scan < n) {
                size_t wordEnd = scan;
                while (wordEnd < n && text[wordEnd] != ' ') ++wordEnd;
                size_t nextWord = wordEnd;
                while (nextWord < n && text[nextWord] == ' ') ++nextWord;
                float w = TextWidth(font, std::string(text.substr(lineStart, wordEnd - lineStart)));
                if (w <= textW) {
                    bestEnd = wordEnd;
                    bestW = w;
                    scan = nextWord;
                } else {
                    break;
                }
            }
            if (bestEnd == lineStart) {
                size_t end = lineStart + 1;
                while (end < n && ((unsigned char)text[end] & 0xC0) == 0x80) ++end;
                while (end < n) {
                    size_t next = end + 1;
                    while (next < n && ((unsigned char)text[next] & 0xC0) == 0x80) ++next;
                    if (TextWidth(font, std::string(text.substr(lineStart, next - lineStart))) > textW) break;
                    end = next;
                }
                bestEnd = end;
                bestW = TextWidth(font, std::string(text.substr(lineStart, bestEnd - lineStart)));
            }
            p.allRows.push_back({(uint32_t)lineStart, (uint32_t)(bestEnd - lineStart), ry, rowH, bestW});
            ++vl.rowCount;
            ry += rowH;
            pos = bestEnd;
        }
        if (vl.rowCount == 0) {
            p.allRows.push_back({0, 0, 0, rowH, 0});
            vl.rowCount = 1;
            ry = rowH;
        }
        vl.height = ry;
        y += ry + lineGap;
    }
    p.contentHeight = y;
}

void ClampLyricsScroll() {
    const float bodyH = BodyHeight();
    const float topPad = S(p.doc.synced ? 40 : 14);
    const float botPad = p.doc.synced ? std::max(S(80), bodyH / 2) : S(32) + (p.source.empty() ? 0 : S(28));
    float minScroll = p.doc.synced ? -std::max(0.0f, bodyH / 4) : 0.0f;
    float maxScroll = std::max(0.0f, p.contentHeight + topPad + botPad - bodyH);
    p.scroll = std::clamp(p.scroll, minScroll, maxScroll);
    p.target = std::clamp(p.target, minScroll, maxScroll);
}

void DrawFadeStrip(const Rect& r, uint32_t bg, bool topDown) {
    if (r.h < 2 || r.w < 1) return;
    SDL_FColor opaque = FColor(bg, 1.0f);
    SDL_FColor clear = FColor(bg, 0.0f);
    SDL_FColor cTop = topDown ? opaque : clear;
    SDL_FColor cBot = topDown ? clear : opaque;
    SDL_Vertex v[4] = {
        {{r.x, r.y}, cTop, {0, 0}},
        {{r.R(), r.y}, cTop, {0, 0}},
        {{r.R(), r.B()}, cBot, {0, 0}},
        {{r.x, r.B()}, cBot, {0, 0}},
    };
    int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(g.renderer, nullptr, v, 4, idx, 6);
}

void DrawExpandGlyph(const Rect& r, bool expanded, uint32_t rgb) {
    float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    float d = S(4), arm = S(3), w = std::max(1.2f, S(1.3f));
    if (!expanded) {
        ThickLine(cx - d, cy + d, cx + d, cy - d, w, rgb);
        ThickLine(cx + d - arm, cy - d, cx + d, cy - d, w, rgb);
        ThickLine(cx + d, cy - d, cx + d, cy - d + arm, w, rgb);
        ThickLine(cx - d + arm, cy + d, cx - d, cy + d, w, rgb);
        ThickLine(cx - d, cy + d, cx - d, cy + d - arm, w, rgb);
    } else {
        ThickLine(cx + d, cy - d, cx + 1, cy - 1, w, rgb);
        ThickLine(cx + 1 + arm, cy - 1, cx + 1, cy - 1, w, rgb);
        ThickLine(cx + 1, cy - 1, cx + 1, cy - 1 - arm, w, rgb);
        ThickLine(cx - d, cy + d, cx - 1, cy + 1, w, rgb);
        ThickLine(cx - 1 - arm, cy + 1, cx - 1, cy + 1, w, rgb);
        ThickLine(cx - 1, cy + 1, cx - 1, cy + 1 + arm, w, rgb);
    }
}

void DrawBreakDots(float leftX, float centerY, double progress, uint32_t bg, const Palette& p2) {
    const float baseR = S(p.layoutLarge ? 5 : 4);
    const float step = S(p.layoutLarge ? 18 : 14);
    for (int d = 0; d < 3; ++d) {
        double local = std::clamp((progress - d / 3.0) * 3.0, 0.0, 1.0);
        int pct = (int)(26 + local * 74);
        uint32_t col = local > 0.01 ? Mix(bg, p2.accent, pct) : Mix(bg, p2.sub, 34);
        float rad = baseR + (local > 0.15 && local < 0.95 ? S(1) : 0);
        float cx = leftX + baseR + d * step;
        FillRound({cx - rad, centerY - rad, rad * 2, rad * 2}, rad, col);
    }
}

void DrawWordSyncedLine(Font font, const VisualLine& vl, size_t lineIdx, float textX, float topY, uint32_t bg,
                        const Palette& p2, const SDL_Rect& bodyClip) {
    const std::string_view srcText = p.doc.LineText(lineIdx);
    const uint32_t dimCol = Mix(bg, p2.text, 46);
    const lyrics::WordSweep sw = lyrics::EvaluateWords(p.doc, lineIdx, p.lastEffectivePos);
    const size_t activeEnd = sw.activeOffset + sw.activeLength;

    for (uint32_t r = 0; r < vl.rowCount; ++r) {
        const RowSpan& row = p.allRows[vl.rowStart + r];
        if (row.len == 0) continue;
        float ry = topY + row.y;
        std::string chunk(srcText.substr(row.start, row.len));
        const size_t rowEnd = (size_t)row.start + row.len;

        DrawText(font, chunk, textX, ry, dimCol);

        float sweepPx = 0;
        float underStart = -1, underEnd = -1;
        if (sw.completedBytes >= rowEnd) {
            sweepPx = row.width;
        } else if (activeEnd > row.start && sw.activeOffset < rowEnd) {
            size_t beforeLen = sw.activeOffset > row.start ? sw.activeOffset - row.start : 0;
            size_t wordClipEnd = std::min(activeEnd, rowEnd);
            size_t wordClipLen = wordClipEnd > row.start + beforeLen ? wordClipEnd - (row.start + beforeLen) : 0;
            float beforeW = beforeLen > 0 ? TextWidth(font, std::string(srcText.substr(row.start, beforeLen))) : 0.0f;
            float wordW = wordClipLen > 0 ? TextWidth(font, std::string(srcText.substr(row.start + beforeLen, wordClipLen))) : 0.0f;
            sweepPx = beforeW + wordW * (float)sw.activeFraction;
            underStart = beforeW;
            underEnd = beforeW + wordW;
        } else if (sw.completedBytes > row.start) {
            sweepPx = TextWidth(font, std::string(srcText.substr(row.start, sw.completedBytes - row.start)));
        }

        if (sweepPx > 0.5f) {
            int cx0 = std::max(bodyClip.x, (int)std::floor(textX));
            int cy0 = std::max(bodyClip.y, (int)std::floor(ry));
            int cx1 = std::min(bodyClip.x + bodyClip.w, (int)std::ceil(textX + sweepPx));
            int cy1 = std::min(bodyClip.y + bodyClip.h, (int)std::ceil(ry + row.height));
            if (cx1 > cx0 && cy1 > cy0) {
                SDL_Rect subClip{cx0, cy0, cx1 - cx0, cy1 - cy0};
                SDL_SetRenderClipRect(g.renderer, &subClip);
                DrawText(font, chunk, textX, ry, p2.text);
                SDL_SetRenderClipRect(g.renderer, &bodyClip);
            }
        }
        if (underStart >= 0 && underEnd > underStart) {
            Fill({textX + underStart, ry + row.height - S(3), underEnd - underStart, std::max(1.0f, S(2))}, p2.accent);
        }
    }
}

void UpdateControlRects(const Rect& area) {
    const float pad = S(14);
    const float btnH = S(22);
    const float cy = area.y + S(18);
    float rx = area.R() - pad;

    if (g.settings.size == ViewSize::Normal && !InternetRadio().active && !OnlineBrowseActive()) {
        const float expandW = S(24);
        p.rcExpand = {rx - expandW, cy - btnH / 2, expandW, btnH};
        rx -= expandW + S(6);
    } else {
        p.rcExpand = {};
    }

    if (p.doc.synced) {
        const float stepW = S(20);
        p.rcPlus = {rx - stepW, cy - btnH / 2, stepW, btnH};
        rx -= stepW + S(2);
        if (std::abs(p.userOffset) >= 0.005) {
            const float offW = S(44);
            p.rcOffset = {rx - offW, cy - btnH / 2, offW, btnH};
            rx -= offW + S(2);
        } else {
            p.rcOffset = {};
        }
        p.rcMinus = {rx - stepW, cy - btnH / 2, stepW, btnH};
    } else {
        p.rcMinus = p.rcOffset = p.rcPlus = {};
    }

    if (p.userScrolled && p.doc.synced && g.playing == p.loadedFor && p.loadedFor != kNone) {
        const float pillW = S(116), pillH = S(28);
        p.rcFollow = {area.x + (area.w - pillW) / 2, area.B() - S(16) - pillH, pillW, pillH};
    } else {
        p.rcFollow = {};
    }
}

}  // namespace

bool LyricsShown() { return g.settings.lyricsPanel; }
bool LyricsExpanded() { return g.settings.lyricsPanel && p.expanded; }
float LyricsWidth() { return LyricsShown() ? S(300) : 0; }

void ToggleLyricsExpanded() {
    if (!LyricsShown()) return;
    p.expanded = !p.expanded;
    p.layoutWidth = -1;
    g.redraw = true;
}

void ToggleLyrics() {
    g.settings.lyricsPanel = !g.settings.lyricsPanel;
    if (!g.settings.lyricsPanel) {
        p.expanded = false;
        ++p.generation;
        p.requested = p.loadedFor = kNone;
        p.doc = {};
        p.visual.clear();
        p.allRows.clear();
        p.live = {};
        CancelFetch();
    }
    SaveSettings();
    g.redraw = true;
}

void OnLyricsLoaded(LPARAM lp) {
    std::unique_ptr<Loaded> r(reinterpret_cast<Loaded*>(lp));
    if (p.worker.joinable()) p.worker.join();
    p.loading = false;
    if (p.stopping || !LyricsShown() || r->generation != p.generation || r->id != p.requested) {
        StartLoad();
        return;
    }
    p.loadedFor = r->id;
    p.doc = std::move(r->doc);
    p.source = std::move(r->source);
    p.fetched = std::move(r->fetched);
    p.userOffset = FindTrackOffset(p.loadedFor);
    BuildVisualLines();
    p.scroll = p.target = 0;
    p.live = {};
    p.userScrolled = false;
    p.lastAnim = std::chrono::steady_clock::now();
    if (p.area.w > 0 && p.doc.synced && g.playing == p.loadedFor) {
        LayoutLyrics(p.area.w);
        const double trackDur = g_lib.Contains(p.loadedFor) ? g_lib[p.loadedFor].durationMs / 1000.0 : 0.0;
        p.live = lyrics::Evaluate(p.doc, g.engine.Position(), p.userOffset, trackDur);
        p.lastEffectivePos = g.engine.Position() + p.userOffset + kLeadSec;
        if (p.live.focusLine >= 0 && p.live.focusLine < (int)p.visual.size()) {
            const VisualLine& l = p.visual[p.live.focusLine];
            float anchorY = (p.live.inBreak && l.breakAbove) ? l.breakTop + S(16) : l.top + l.height / 2;
            p.scroll = p.target = anchorY + S(40) - BodyHeight() * 0.36f;
            ClampLyricsScroll();
        }
    }
    g.redraw = true;
}

void LyricsTick() {
    if (!LyricsShown()) return;
    if (g.playing != p.requested) {
        p.requested = g.playing;
        ++p.generation;
        p.doc = {};
        p.visual.clear();
        p.allRows.clear();
        p.live = {};
        CancelFetch();
        p.loadedFor = g.playing;
        p.scroll = p.target = 0;
        p.userScrolled = false;
        StartLoad();
    }
    if (!p.doc.synced || p.visual.empty() || p.loadedFor != g.playing || p.layoutWidth < 0) return;

    const auto now = std::chrono::steady_clock::now();
    double dt = p.lastAnim.time_since_epoch().count()
                    ? std::clamp(std::chrono::duration<double>(now - p.lastAnim).count(), 0.001, 0.05)
                    : 0.016;
    p.lastAnim = now;

    const double enginePos = g.engine.Position();
    const double trackDur = g_lib.Contains(p.loadedFor) ? g_lib[p.loadedFor].durationMs / 1000.0 : 0.0;
    p.live = lyrics::Evaluate(p.doc, enginePos, p.userOffset, trackDur);
    p.lastEffectivePos = enginePos + p.userOffset + kLeadSec;

    if (!p.userScrolled && p.live.focusLine >= 0 && p.live.focusLine < (int)p.visual.size()) {
        const VisualLine& l = p.visual[p.live.focusLine];
        float anchorY = (p.live.inBreak && l.breakAbove) ? l.breakTop + S(16) : l.top + l.height / 2;
        p.target = anchorY + S(40) - BodyHeight() * 0.36f;
    }
    ClampLyricsScroll();
    float diff = p.target - p.scroll;
    if (std::fabs(diff) >= 0.35f) {
        float factor = 1.0f - std::exp(-11.0f * (float)dt);
        p.scroll += diff * factor;
        if (std::fabs(p.target - p.scroll) < 0.35f) p.scroll = p.target;
    } else {
        p.scroll = p.target;
    }
}

void StopLyrics() {
    p.stopping = true;
    CancelFetch();
    if (p.worker.joinable()) p.worker.join();
    p.loading = false;
}

bool LyricsAnimating() {
    if (!LyricsShown() || !p.doc.synced || p.loadedFor != g.playing || g.playing == kNone) return false;
    return !g.engine.Paused() || std::fabs(p.target - p.scroll) >= 0.35f;
}

int LyricsLineAt(float x, float y) {
    if (!p.body.In(x, y) || p.visual.empty()) return -1;
    const float topPad = S(p.doc.synced ? 40 : 14);
    const float at = y - p.body.y - topPad + p.scroll;
    for (int i = 0; i < (int)p.visual.size(); ++i) {
        if (p.doc.lines[i].instrumental) continue;
        if (at >= p.visual[i].top - S(4) && at < p.visual[i].top + p.visual[i].height + S(6)) return i;
    }
    return -1;
}

bool LyricsHasLines() { return !p.visual.empty(); }
bool LyricsIsSynced() { return p.doc.synced; }
bool LyricsHasOffset() { return p.doc.synced && std::abs(p.userOffset) >= 0.005; }

void LyricsCopyLine(int idx) {
    if (idx >= 0 && idx < (int)p.doc.lines.size() && p.doc.lines[idx].textLen > 0)
        SDL_SetClipboardText(std::string(p.doc.LineText((size_t)idx)).c_str());
}

void LyricsCopyAll() {
    std::string text = lyrics::PlainText(p.doc);
    if (!text.empty()) SDL_SetClipboardText(text.c_str());
}

void LyricsAdjustOffset(double delta) {
    if (!p.doc.synced || p.loadedFor == kNone) return;
    p.userOffset = std::clamp(p.userOffset + delta, -30.0, 30.0);
    if (std::abs(p.userOffset) < 0.005) p.userOffset = 0.0;
    StoreTrackOffset(p.loadedFor, p.userOffset);
    p.userScrolled = false;
    g.redraw = true;
}

void LyricsResetOffset() {
    if (!p.doc.synced || p.loadedFor == kNone) return;
    p.userOffset = 0.0;
    StoreTrackOffset(p.loadedFor, 0.0);
    p.userScrolled = false;
    g.redraw = true;
}

void DrawLyrics(const Rect& area, const Palette& p2, float mouseX, float mouseY) {
    p.area = area;
    p.body = {area.x, area.y + HeaderHeight(), area.w, std::max(0.0f, area.h - HeaderHeight())};
    const ThemeMode m = g.settings.theme;
    const bool standard = m == ThemeMode::System || m == ThemeMode::Light || m == ThemeMode::Dark;
    const uint32_t bg = (standard && AlbumColourConfig().mode != AlbumColours::Off) ? Mix(p2.bg, p2.surface, 55) : p2.bg;
    Fill(area, bg);
    Fill({area.x, area.y, 1, area.h}, p2.border);
    UpdateControlRects(area);

    const float pad = S(16);
    const float rightLimit = (p.rcMinus.w > 0 ? p.rcMinus.x : p.rcExpand.w > 0 ? p.rcExpand.x : area.R() - pad) - S(6);

    DrawText(Font::Bold, "Lyrics", area.x + pad, area.y + S(8), p2.text, std::max(0.0f, rightLimit - (area.x + pad)));
    if (p.doc.synced) {
        const char* badge = p.doc.wordSynced ? "Word sync" : "Synced";
        float bx = area.x + pad + TextWidth(Font::Bold, "Lyrics") + S(8);
        float bw = TextWidth(Font::Small, badge) + S(10);
        if (bx + bw <= rightLimit) {
            Rect br{bx, area.y + S(10), bw, S(16)};
            FillRound(br, S(5), Mix(bg, p2.accent, p2.dark ? 18 : 12));
            DrawText(Font::Small, badge, br.x, TextY(br, Font::Small), p2.accent, br.w, 1);
        }
    }

    auto drawBtn = [&](const Rect& r, const char* label, bool accentText = false) {
        if (r.w <= 0) return;
        bool hot = r.In(mouseX, mouseY);
        FillRound(r, S(5), hot ? p2.hover : Mix(bg, p2.surface2, 70));
        FrameRound(r, S(5), hot ? p2.accent : Mix(bg, p2.border, 85));
        if (label) DrawText(Font::Small, label, r.x, TextY(r, Font::Small), accentText ? p2.accent : p2.text, r.w, 1);
    };
    if (p.rcMinus.w > 0) drawBtn(p.rcMinus, "\xE2\x88\x92");
    if (p.rcOffset.w > 0) drawBtn(p.rcOffset, lyrics::FormatOffset(p.userOffset).c_str(), true);
    if (p.rcPlus.w > 0) drawBtn(p.rcPlus, "+");
    if (p.rcExpand.w > 0) {
        drawBtn(p.rcExpand, nullptr);
        DrawExpandGlyph(p.rcExpand, p.expanded, p.rcExpand.In(mouseX, mouseY) ? p2.accent : p2.sub);
    }

    std::wstring song = p.loadedFor != kNone && g_lib.Contains(p.loadedFor)
                            ? FormatForTrack(L"%title%[ \x00B7 %artist%]", p.loadedFor, false)
                            : L"";
    DrawText(Font::Normal, Utf8(song), area.x + pad, area.y + S(27), p2.sub, std::max(0.0f, area.w - 2 * pad));
    Fill({area.x + pad, area.y + HeaderHeight() - 1, std::max(0.0f, area.w - 2 * pad), 1}, Mix(bg, p2.border, 80));

    SDL_Rect clip{(int)p.body.x, (int)p.body.y, (int)p.body.w, (int)p.body.h};
    SDL_SetRenderClipRect(g.renderer, &clip);

    if (p.visual.empty()) {
        const char* hint = g.playing == kNone
                               ? "Lyrics of the playing song show here."
                               : p.loading ? (p.cancel ? "Looking for synced lyrics online..." : "")
                                           : (online::AnyLyricsSource()
                                                  ? "No lyrics found for this song.\n\nAdd them in the tag editor (Alt+Enter), "
                                                    "or place a .lrc file beside the track."
                                                  : "No lyrics for this song.\n\nTurn on LrcLib in Preferences \xE2\x96\xB8 Online "
                                                    "for automatic real-time synced lyrics, add lyrics in the tag editor "
                                                    "(Alt+Enter), or place a .lrc file beside the song.");
        float y = p.body.y + S(28);
        float hintW = std::max(S(60), area.w - 2 * pad);
        std::string text = hint;
        size_t start = 0;
        for (;;) {
            size_t end = text.find('\n', start);
            std::string paragraph = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
            for (const std::string& line : Wrap(Font::Normal, paragraph, hintW)) {
                DrawText(Font::Normal, line, area.x + pad, y, p2.sub, hintW, 1);
                y += LineHeight(Font::Normal) + S(2);
            }
            if (paragraph.empty()) y += LineHeight(Font::Normal);
            if (end == std::string::npos) break;
            start = end + 1;
        }
    } else {
        LayoutLyrics(area.w);
        ClampLyricsScroll();
        const float topPad = S(p.doc.synced ? 40 : 14);
        const float y0 = p.body.y + topPad - p.scroll;
        const float colX = area.x + p.layoutColX, colW = p.layoutColW;
        const float textX = p.doc.synced ? colX + S(14) : colX;
        const bool isLiveSong = p.doc.synced && g.playing == p.loadedFor && p.loadedFor != kNone;
        const int hoverLine = (isLiveSong && !p.rcFollow.In(mouseX, mouseY)) ? LyricsLineAt(mouseX, mouseY) : -1;
        Font lineFont = p.doc.synced ? SyncFont(p.layoutLarge) : PlainFont();

        if (isLiveSong && p.live.activeFirst >= 0 && p.live.activeLast < (int)p.visual.size()) {
            const VisualLine& firstV = p.visual[p.live.activeFirst];
            const VisualLine& lastV = p.visual[p.live.activeLast];
            float cardTop = y0 + firstV.top - S(6);
            float cardBot = y0 + lastV.top + lastV.height + S(6);
            if (cardBot >= p.body.y && cardTop <= p.body.B()) {
                FillRound({colX - S(4), cardTop, colW + S(8), cardBot - cardTop}, S(8),
                          Mix(bg, p2.accent, p2.dark ? 11 : 8));
                float barX = colX + S(3), barW = std::max(2.0f, S(3));
                float barTop = cardTop + S(6), barH = std::max(0.0f, cardBot - cardTop - S(12));
                if (barH > 0) {
                    Fill({barX, barTop, barW, barH}, Mix(bg, p2.accent, 26));
                    Fill({barX, barTop, barW, std::max(S(3), barH * (float)p.live.lineProgress)}, p2.accent);
                }
            }
        }

        if (isLiveSong && p.live.inBreak && p.live.breakAnchor >= 0 && p.live.breakAnchor < (int)p.visual.size()) {
            const VisualLine& anchor = p.visual[p.live.breakAnchor];
            float dotY = anchor.breakAbove ? (y0 + anchor.breakTop + S(p.layoutLarge ? 16 : 13))
                                           : (y0 + anchor.top - S(12));
            if (dotY + S(12) >= p.body.y && dotY - S(12) <= p.body.B())
                DrawBreakDots(textX, dotY, p.live.breakProgress, bg, p2);
        }

        for (int i = 0; i < (int)p.visual.size(); ++i) {
            const VisualLine& vl = p.visual[i];
            if (p.doc.lines[i].instrumental) continue;
            float top = y0 + vl.top;
            if (top + vl.height + S(8) < p.body.y || top - S(8) > p.body.B()) continue;

            const bool isActive = isLiveSong && i >= p.live.activeFirst && i <= p.live.activeLast;
            const bool isHovered = isLiveSong && i == hoverLine;
            const int passedLimit = p.live.activeFirst >= 0 ? p.live.activeFirst : p.live.breakAnchor;
            const bool isPassed = isLiveSong && passedLimit >= 0 && i < passedLimit;

            if (isHovered && !isActive) {
                FillRound({colX - S(4), top - S(4), colW + S(8), vl.height + S(8)}, S(6), Mix(bg, p2.hover, 85));
            }

            if (isActive && p.doc.lines[i].wordCount > 0) {
                DrawWordSyncedLine(lineFont, vl, (size_t)i, textX, top, bg, p2, clip);
            } else {
                uint32_t col = !p.doc.synced ? p2.text
                               : isActive    ? p2.text
                               : isHovered   ? p2.text
                               : isPassed    ? Mix(bg, p2.sub, 62)
                                             : Mix(bg, p2.text, 70);
                const std::string_view lineText = p.doc.LineText((size_t)i);
                for (uint32_t r = 0; r < vl.rowCount; ++r) {
                    const RowSpan& row = p.allRows[vl.rowStart + r];
                    if (row.len > 0)
                        DrawText(lineFont, std::string(lineText.substr(row.start, row.len)), textX, top + row.y, col);
                }
            }

            if (isHovered && p.doc.lines[i].time >= 0.0) {
                std::string stamp = lyrics::FormatTimestamp(p.doc.lines[i].time);
                float tw = TextWidth(Font::Small, stamp) + S(10);
                float th = LineHeight(Font::Small) + S(4);
                Rect tr{colX + colW - tw, top + S(1), tw, th};
                FillRound(tr, S(5), Mix(bg, p2.surface2, 85));
                FrameRound(tr, S(5), Mix(bg, p2.border, 85));
                DrawText(Font::Small, stamp, tr.x, TextY(tr, Font::Small), p2.sub, tr.w, 1);
            }
        }

        if (!p.source.empty())
            DrawText(Font::Normal, "Lyrics from " + p.source, textX, y0 + p.contentHeight + S(10), p2.sub, colW, 0);

        // Soft top & bottom gradient fade masks.
        const float fh = std::min(S(28), p.body.h / 4);
        DrawFadeStrip({p.body.x + 1, p.body.y, std::max(0.0f, p.body.w - 1), fh}, bg, true);
        DrawFadeStrip({p.body.x + 1, p.body.B() - fh, std::max(0.0f, p.body.w - 1), fh}, bg, false);

        // Floating "Sync to song" pill when scrolled away during real-time playback.
        if (p.rcFollow.w > 0) {
            bool hot = p.rcFollow.In(mouseX, mouseY);
            FillRound(p.rcFollow, S(14), hot ? p2.hover : p2.surface2);
            FrameRound(p.rcFollow, S(14), hot ? p2.accent : p2.border);
            float dotR = S(3);
            FillRound({p.rcFollow.x + S(12), p.rcFollow.y + p.rcFollow.h / 2 - dotR, dotR * 2, dotR * 2}, dotR, p2.accent);
            DrawText(Font::Small, "Sync to song", p.rcFollow.x + S(24), TextY(p.rcFollow, Font::Small), p2.text,
                     p.rcFollow.w - S(30));
        }
    }
    SDL_SetRenderClipRect(g.renderer, nullptr);
}

bool CanSaveFetchedLyrics(bool tags) {
    if (p.fetched.empty() || p.loadedFor == kNone || !g_lib.Contains(p.loadedFor)) return false;
    const std::wstring path = g_lib.Path(p.loadedFor);
    return tags ? CanWriteTags(path) : !IsSubtrack(path);
}

void SaveFetchedLyrics(bool tags) {
    if (!CanSaveFetchedLyrics(tags)) return;
    std::string payload = p.doc.synced && std::abs(p.userOffset) >= 0.005
                              ? lyrics::ApplyOffsetToLrc(p.fetched, p.userOffset)
                              : p.fetched;
    if (tags) {
        TagEdit edit;
        edit.lyrics = std::move(payload);
        SubmitTagWrites({{p.loadedFor, edit}}, true);
        return;
    }
    std::wstring error;
    switch (online::WriteLrcFile(AudioFileOf(g_lib.Path(p.loadedFor)), payload, error)) {
        case online::FolderWrite::Written:
            g_lib.SetLyrics(p.loadedFor, CleanSearchableLyrics(payload));
            ShowMessage(L"Saved the lyrics as a .lrc file beside the song.");
            break;
        case online::FolderWrite::Exists: ShowMessage(L"A .lrc file with this name is already there; it was kept."); break;
        case online::FolderWrite::Failed: ShowMessage(L"Couldn't save the .lrc file: " + error + L"."); break;
    }
}

void LyricsSourcesChanged() {
    if (!LyricsShown()) return;
    if (!p.doc.Empty() && p.doc.synced && p.fetched.empty()) return;  // local synced lyrics stay
    p.requested = kNone;
    g.redraw = true;
}

void LyricsWheel(float dy) {
    p.scroll -= dy * S(56);
    p.target = p.scroll;
    p.userScrolled = true;
    ClampLyricsScroll();
    g.redraw = true;
}

bool LyricsMouseDown(float x, float y, int clicks) {
    if (!p.area.In(x, y)) return false;
    const double step = (SDL_GetModState() & SDL_KMOD_SHIFT) ? 1.0 : 0.25;
    if (p.rcFollow.In(x, y)) {
        p.userScrolled = false;
        p.lastAnim = std::chrono::steady_clock::now();
        g.redraw = true;
        return true;
    }
    if (p.rcExpand.In(x, y)) {
        ToggleLyricsExpanded();
        return true;
    }
    if (p.rcMinus.In(x, y)) {
        LyricsAdjustOffset(-step);
        return true;
    }
    if (p.rcPlus.In(x, y)) {
        LyricsAdjustOffset(+step);
        return true;
    }
    if (p.rcOffset.In(x, y)) {
        LyricsResetOffset();
        return true;
    }
    if (y < p.body.y && clicks >= 2 && g.settings.size == ViewSize::Normal && !InternetRadio().active && !OnlineBrowseActive()) {
        ToggleLyricsExpanded();
        return true;
    }
    if (!p.body.In(x, y) || !p.doc.synced || g.playing != p.loadedFor || p.loadedFor == kNone) return false;
    int idx = LyricsLineAt(x, y);
    if (idx >= 0 && idx < (int)p.doc.lines.size()) {
        SeekTo(std::max(0.0, p.doc.lines[idx].time - p.userOffset));
        p.userScrolled = false;
        p.lastAnim = std::chrono::steady_clock::now();
        g.redraw = true;
        return true;
    }
    return false;
}

}  // namespace lx
