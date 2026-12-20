// Real-time lyrics panel: beside the track list (or expanded to fill the main view), the playing
// song's lyrics from a .lrc file or tags (including ID3v2 SYLT / Vorbis SYNCEDLYRICS). Timed
// lyrics (standard LRC and Enhanced LRC <mm:ss.xx> word timing) follow playback in real time with
// smooth scrolling, word-by-word sweep, active line progress, instrumental break dots, live timing
// adjustment, and click-to-seek. Plain lyrics scroll with the wheel.
#include "app.h"
#include "app_search_online.h"

#include "lyrics.h"
#include "metadata_fetch.h"
#include "tagwriter.h"

#include <cmath>

namespace app {

namespace {

const wchar_t kLyricsClass[] = L"CordinalLyrics";
constexpr UINT WM_APP_LYRICS = WM_APP + 1;  // lParam = Loaded* (owned by the receiver)
constexpr UINT_PTR kAnimTimer = 1;
constexpr double kLeadSec = 0.08;

Rgb MixRgb(Rgb a, Rgb b, int pct) {
    Rgb out = 0;
    for (int sh : {16, 8, 0}) {
        int v = (int)((a >> sh) & 0xFF) + ((int)((b >> sh) & 0xFF) - (int)((a >> sh) & 0xFF)) * pct / 100;
        out |= (Rgb)(v < 0 ? 0 : (v > 255 ? 255 : v)) << sh;
    }
    return out;
}

// Pure POD layout structs backed by flat pools: zero per-line heap allocs and minimal template code.
struct RowSpan {
    uint32_t start, len;
    int y, height, width;
};

struct VisualLine {
    uint32_t textOff, textLen;
    uint32_t rowStart, rowCount;
    int top, height, breakTop;
    bool breakAbove;
};

struct Loaded {
    TrackId id;
    uint64_t generation;
    lyrics::Document doc;
    std::wstring source;
    std::string fetched;
};

enum class HeaderHit : uint8_t { None, Expand, Minus, Offset, Plus, Follow };

struct OffsetEntry {
    TrackId id;
    double sec;
};

struct Panel {
    HWND hwnd = nullptr;
    bool shown = false, expanded = false;
    TrackId loadedFor = kNone, requested = kNone;
    bool loading = false, stopping = false;
    uint64_t generation = 0;
    std::thread worker;

    lyrics::Document doc;
    std::wstring widePool;
    std::vector<VisualLine> visual;
    std::vector<RowSpan> allRows;
    int layoutWidth = -1, layoutColX = 0, layoutColW = 0, contentHeight = 0;
    bool layoutLarge = false;

    double scroll = 0, target = 0, userOffset = 0;
    OffsetEntry trackOffsets[16]{};
    int offsetCount = 0;
    lyrics::LiveState live{};
    double lastEffectivePos = 0;
    int lastProgressPx = -1, lastBreakStep = -1;
    ULONGLONG lastAnimTick = 0;
    bool userScrolled = false, timerActive = false;

    int hoverLine = -1;
    HeaderHit hoverHit = HeaderHit::None;
    bool trackingMouse = false;
    RECT rcExpand{}, rcMinus{}, rcOffset{}, rcPlus{}, rcFollow{};

    HFONT fontSync = nullptr, fontPlain = nullptr, fontBadge = nullptr;
    UINT fontDpi = 0;
    bool fontLarge = false;
    const wchar_t* fontFace = nullptr;
    HBITMAP fadeStrip = nullptr;
    Rgb fadeBg = kNoRgb;
    int fadeH = 0;

    std::shared_ptr<online::Cancel> cancel;
    std::wstring source;
    std::string fetched;
};

Panel* g_panel = nullptr;
Panel& Pnl() {
    if (!g_panel) g_panel = new Panel();
    return *g_panel;
}

void DestroyGdi(Panel& p) {
    for (HFONT* f : {&p.fontSync, &p.fontPlain, &p.fontBadge})
        if (*f) { DeleteObject(*f); *f = nullptr; }
    if (p.fadeStrip) { DeleteObject(p.fadeStrip); p.fadeStrip = nullptr; }
    p.fontDpi = 0;
    p.fontFace = nullptr;
    p.fadeBg = kNoRgb;
    p.fadeH = 0;
    p.layoutWidth = -1;
}

void EnsureFonts(Panel& p, bool large) {
    const Theme& theme = ThemeInfo(g.themeMode);
    if (p.fontSync && p.fontDpi == g.dpi && p.fontLarge == large && p.fontFace == theme.font) return;
    for (HFONT* f : {&p.fontSync, &p.fontPlain, &p.fontBadge})
        if (*f) { DeleteObject(*f); *f = nullptr; }
    LOGFONTW lf{};
    GetObjectW(g.font, sizeof(lf), &lf);
    const int pxScale = ((int)g.dpi + 48) / 96 > 1 ? ((int)g.dpi + 48) / 96 : 1;
    const bool isPixel = theme.font && theme.fontResource;
    const int weights[3] = {FW_BOLD, FW_NORMAL, FW_SEMIBOLD};
    const int dips[3] = {large ? 22 : 16, large ? 15 : 13, 11};
    const int pixM[3] = {large ? 2 : 1, 0, 0};
    HFONT* dst[3] = {&p.fontSync, &p.fontPlain, &p.fontBadge};
    for (int i = 0; i < 3; ++i) {
        LOGFONTW f = lf;
        f.lfWeight = weights[i];
        if (isPixel) { if (pixM[i] > 0) f.lfHeight = -theme.fontPx * pxScale * pixM[i]; }
        else f.lfHeight = -S(dips[i]);
        *dst[i] = CreateFontIndirectW(&f);
    }
    p.fontDpi = g.dpi;
    p.fontLarge = large;
    p.fontFace = theme.font;
    p.layoutWidth = -1;
}

int BodyHeight(const Panel& p) {
    RECT rc{};
    if (p.hwnd) GetClientRect(p.hwnd, &rc);
    int h = (int)rc.bottom - S(50);
    return h > 0 ? h : 0;
}

void ResetLyrics(Panel& p, bool dropOffsets) {
    ++p.generation;
    p.doc = {};
    p.widePool.clear();
    p.visual.clear();
    p.allRows.clear();
    p.live = {};
    p.hoverLine = -1;
    p.scroll = p.target = 0;
    p.userScrolled = false;
    p.layoutWidth = -1;
    if (dropOffsets) p.offsetCount = 0;
    if (p.timerActive && p.hwnd) KillTimer(p.hwnd, kAnimTimer);
    p.timerActive = false;
    if (p.cancel) p.cancel->Stop();
    p.source.clear();
    p.fetched.clear();
}

uint32_t Utf8ToWideIdx(std::string_view utf8, size_t bytePos) {
    if (bytePos > utf8.size()) bytePos = utf8.size();
    if (bytePos == 0) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)bytePos, nullptr, 0);
    return n > 0 ? (uint32_t)n : 0;
}

void BuildVisualLines(Panel& p) {
    p.widePool.clear();
    p.visual.clear();
    p.allRows.clear();
    p.visual.reserve(p.doc.lines.size());
    int lastVocal = -1;
    for (size_t i = 0; i < p.doc.lines.size(); ++i) {
        const lyrics::Line& src = p.doc.lines[i];
        std::wstring w = FromUtf8(p.doc.LineText(i));
        VisualLine vl{(uint32_t)p.widePool.size(), (uint32_t)w.size(), 0, 0, 0, 0, 0, false};
        p.widePool += w;
        if (p.doc.synced && !src.instrumental) {
            if (lastVocal < 0) {
                vl.breakAbove = src.time >= 2.0;
            } else {
                bool brk = src.time - p.doc.lines[lastVocal].time >= 12.0;
                for (int k = lastVocal + 1; !brk && k < (int)i; ++k)
                    brk = p.doc.lines[k].instrumental && src.time - p.doc.lines[k].time >= 2.0;
                vl.breakAbove = brk;
            }
            lastVocal = (int)i;
        }
        p.visual.push_back(vl);
    }
    p.layoutWidth = -1;
}

std::string ReadLrcUtf8(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    std::string bytes;
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20)) {
        bytes.resize((size_t)size.QuadPart);
        DWORD got = 0;
        if (!ReadFile(f, bytes.data(), (DWORD)bytes.size(), &got, nullptr)) got = 0;
        bytes.resize(got);
    }
    CloseHandle(f);
    if (bytes.size() >= 2 && (uint8_t)bytes[0] == 0xFF && (uint8_t)bytes[1] == 0xFE)
        return ToUtf8(std::wstring((const wchar_t*)(bytes.data() + 2), (bytes.size() - 2) / 2));
    if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);
    return bytes;
}

void Load(TrackId id, std::wstring path, HWND notify, uint64_t generation, online::LyricsQuery query,
          std::shared_ptr<online::Cancel> cancel) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    auto* out = new Loaded{id, generation, {}, {}, {}};
    std::wstring audio = AudioFileOf(path);
    size_t dot = audio.find_last_of(L'.'), slash = audio.find_last_of(L"\\/");
    std::string localText;
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash))
        localText = ReadLrcUtf8(audio.substr(0, dot) + L".lrc");
    if (localText.empty()) ReadLyrics(path, localText);

    lyrics::Document localDoc = localText.empty() ? lyrics::Document{} : lyrics::Parse(localText);

    if ((localDoc.Empty() || !localDoc.synced) && cancel) {
        online::LyricsFound found;
        if (online::FetchLyrics(query, *cancel, found)) {
            lyrics::Document onlineDoc = lyrics::Parse(found.text);
            if (localDoc.Empty() || onlineDoc.synced) {
                out->doc = std::move(onlineDoc);
                out->source = online::LyricsSourceHost(found.source);
                out->fetched = std::move(found.text);
            }
        }
    }
    if (out->doc.Empty() && !localDoc.Empty()) out->doc = std::move(localDoc);

    CoUninitialize();
    if (!PostMessageW(notify, WM_APP_LYRICS, 0, (LPARAM)out)) delete out;
}

void StartLoad(Panel& p) {
    if (p.loading || p.stopping || (!p.shown && !LeanLyrics()) || p.requested == kNone || p.requested >= g_lib.Count()) return;
    p.loading = true;
    const Track& t = g_lib[p.requested];
    online::LyricsQuery query{ToUtf8(g_lib.Str(t.artist ? t.artist : t.albumArtist)), ToUtf8(g_lib.Str(t.album)),
                              ToUtf8(g_lib.Str(t.title)), (t.durationMs + 500) / 1000};
    p.cancel = online::AnyLyricsSource() ? std::make_shared<online::Cancel>() : nullptr;
    p.worker = std::thread(Load, p.requested, g_lib.Path(p.requested), p.hwnd, p.generation, std::move(query), p.cancel);
}

void SetOffset(Panel& p, double next) {
    if (!p.doc.synced || p.loadedFor == kNone) return;
    p.userOffset = std::abs(next) < 0.005 ? 0.0 : (next < -30.0 ? -30.0 : (next > 30.0 ? 30.0 : next));
    int slot = -1;
    for (int i = 0; i < p.offsetCount; ++i)
        if (p.trackOffsets[i].id == p.loadedFor) { slot = i; break; }
    if (slot >= 0) {
        if (p.userOffset == 0.0) p.trackOffsets[slot] = p.trackOffsets[--p.offsetCount];
        else p.trackOffsets[slot].sec = p.userOffset;
    } else if (p.userOffset != 0.0) {
        p.trackOffsets[p.offsetCount < 16 ? p.offsetCount++ : 15] = {p.loadedFor, p.userOffset};
    }
    p.userScrolled = false;
    LyricsTick();
    InvalidateRect(p.hwnd, nullptr, FALSE);
}

void LayoutLines(Panel& p, HDC dc, int clientWidth) {
    const bool large = p.expanded && clientWidth >= S(500);
    EnsureFonts(p, large);
    if (clientWidth == p.layoutWidth && large == p.layoutLarge) return;
    p.layoutWidth = clientWidth;
    p.layoutLarge = large;
    p.allRows.clear();

    const int pad = S(large ? 28 : 16);
    int avail = clientWidth - 2 * pad;
    if (avail < S(60)) avail = S(60);
    const int maxCol = (large && avail > S(680)) ? S(680) : avail;
    p.layoutColW = maxCol;
    p.layoutColX = pad + (avail - maxCol) / 2;

    HGDIOBJ old = SelectObject(dc, p.doc.synced ? p.fontSync : p.fontPlain);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    int rowH = (int)tm.tmHeight + S(p.doc.synced ? (large ? 5 : 4) : 2);
    if (rowH < S(14)) rowH = S(14);
    int textW = p.doc.synced ? maxCol - S(22) : maxCol;
    if (textW < S(40)) textW = S(40);
    const int lineGap = p.doc.synced ? S(large ? 18 : 14) : S(4);
    const int breakSpace = S(large ? 36 : 30);

    int y = 0;
    for (size_t i = 0; i < p.visual.size(); ++i) {
        VisualLine& vl = p.visual[i];
        vl.rowStart = (uint32_t)p.allRows.size();
        vl.rowCount = 0;
        if (p.doc.lines[i].instrumental) { vl.top = y; vl.height = 0; continue; }
        if (vl.breakAbove) { vl.breakTop = y; y += breakSpace; }
        vl.top = y;
        const wchar_t* s = p.widePool.c_str() + vl.textOff;
        const uint32_t n = vl.textLen;
        int ry = 0;
        for (uint32_t pos = 0; pos < n;) {
            while (pos < n && s[pos] == L' ' && vl.rowCount > 0) ++pos;
            if (pos >= n) break;
            uint32_t lineStart = pos, bestEnd = pos, scan = pos;
            int bestW = 0;
            SIZE sz{};
            while (scan < n) {
                uint32_t wordEnd = scan;
                while (wordEnd < n && s[wordEnd] != L' ') ++wordEnd;
                GetTextExtentPoint32W(dc, s + lineStart, (int)(wordEnd - lineStart), &sz);
                if (sz.cx > textW) break;
                bestEnd = wordEnd;
                bestW = sz.cx;
                scan = wordEnd;
                while (scan < n && s[scan] == L' ') ++scan;
            }
            if (bestEnd == lineStart) {
                bestEnd = lineStart + 1;
                GetTextExtentPoint32W(dc, s + lineStart, 1, &sz);
                bestW = sz.cx;
                while (bestEnd < n) {
                    GetTextExtentPoint32W(dc, s + lineStart, (int)(bestEnd + 1 - lineStart), &sz);
                    if (sz.cx > textW) break;
                    ++bestEnd;
                    bestW = sz.cx;
                }
            }
            p.allRows.push_back({lineStart, bestEnd - lineStart, ry, rowH, bestW});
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
    SelectObject(dc, old);
    p.contentHeight = y;
}

void ClampScroll(Panel& p) {
    const int bodyH = BodyHeight(p);
    const int topPad = S(p.doc.synced ? 40 : 14);
    const int botPad = p.doc.synced ? (bodyH / 2 > S(80) ? bodyH / 2 : S(80)) : S(32) + (p.source.empty() ? 0 : S(28));
    double minS = p.doc.synced && bodyH > 0 ? -(double)(bodyH / 4) : 0.0;
    double maxS = (double)(p.contentHeight + topPad + botPad - bodyH);
    if (maxS < 0.0) maxS = 0.0;
    if (p.scroll < minS) p.scroll = minS; else if (p.scroll > maxS) p.scroll = maxS;
    if (p.target < minS) p.target = minS; else if (p.target > maxS) p.target = maxS;
}

void DrawBox(HDC dc, const RECT& r, int radius, Rgb fill, Rgb border) {
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, Ref(fill));
    SetDCPenColor(dc, Ref(border));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, ob);
    SelectObject(dc, op);
}

void DrawLabel(HDC dc, HFONT font, Rgb col, const wchar_t* s, RECT r, UINT flags) {
    SelectObject(dc, font);
    SetTextColor(dc, Ref(col));
    DrawTextW(dc, s, -1, &r, flags | DT_NOPREFIX);
}

void DrawDot(HDC dc, int cx, int cy, int rad, Rgb fill) {
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
    SetDCBrushColor(dc, Ref(fill));
    Ellipse(dc, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
    SelectObject(dc, ob);
    SelectObject(dc, op);
}

void DrawWordSyncedLine(const Panel& p, HDC mem, const VisualLine& vl, size_t lineIdx, int textX, int topY, Rgb bg) {
    const std::string_view lineUtf8 = p.doc.LineText(lineIdx);
    const lyrics::WordSweep sw = lyrics::EvaluateWords(p.doc, lineIdx, p.lastEffectivePos);
    const size_t completedW = Utf8ToWideIdx(lineUtf8, sw.completedBytes);
    const size_t activeWStart = Utf8ToWideIdx(lineUtf8, sw.activeOffset);
    const size_t activeWEnd = Utf8ToWideIdx(lineUtf8, sw.activeOffset + sw.activeLength);
    const Rgb dimCol = MixRgb(bg, P().text, 46);
    const wchar_t* lineBase = p.widePool.c_str() + vl.textOff;

    for (uint32_t r = 0; r < vl.rowCount; ++r) {
        const RowSpan& row = p.allRows[vl.rowStart + r];
        if (row.len == 0) continue;
        const int ry = topY + row.y;
        const wchar_t* ptr = lineBase + row.start;
        const size_t rowEnd = (size_t)row.start + row.len;

        SetTextColor(mem, Ref(dimCol));
        ExtTextOutW(mem, textX, ry, 0, nullptr, ptr, row.len, nullptr);

        int sweepPx = 0, u0 = -1, u1 = -1;
        if (completedW >= rowEnd) {
            sweepPx = row.width;
        } else if (activeWEnd > row.start && activeWStart < rowEnd) {
            size_t bLen = activeWStart > row.start ? activeWStart - row.start : 0;
            size_t wEnd = activeWEnd < rowEnd ? activeWEnd : rowEnd;
            size_t wLen = wEnd > row.start + bLen ? wEnd - (row.start + bLen) : 0;
            SIZE bSz{}, wSz{};
            if (bLen > 0) GetTextExtentPoint32W(mem, ptr, (int)bLen, &bSz);
            if (wLen > 0) GetTextExtentPoint32W(mem, ptr + bLen, (int)wLen, &wSz);
            sweepPx = bSz.cx + (int)(wSz.cx * sw.activeFraction + 0.5);
            u0 = bSz.cx;
            u1 = bSz.cx + wSz.cx;
        } else if (completedW > row.start) {
            SIZE sz{};
            GetTextExtentPoint32W(mem, ptr, (int)(completedW - row.start), &sz);
            sweepPx = sz.cx;
        }

        if (sweepPx > 0) {
            const int saved = SaveDC(mem);
            IntersectClipRect(mem, textX, ry, textX + sweepPx, ry + row.height);
            SetTextColor(mem, Ref(P().text));
            ExtTextOutW(mem, textX, ry, 0, nullptr, ptr, row.len, nullptr);
            if (saved) RestoreDC(mem, saved);
        }
        if (u0 >= 0 && u1 > u0) {
            int uy = ry + row.height - S(3);
            FillSolid(mem, {textX + u0, uy, textX + u1, uy + (S(2) > 1 ? S(2) : 1)}, Ref(P().accent));
        }
    }
}

void PaintContent(HDC mem, RECT rc) {
    Panel& p = Pnl();
    const ThemeMode tm = g.themeMode;
    const Rgb bg = ((tm == ThemeMode::System || tm == ThemeMode::Light || tm == ThemeMode::Dark) && g.playerHue >= 0 &&
                    AlbumColourConfig().mode != AlbumColours::Off)
                       ? MixRgb(P().bg, PlayerSurface(P(), g.playerHue), 65)
                       : P().bg;
    FillSolid(mem, rc, Ref(bg));
    FillSolid(mem, {0, 0, 1, rc.bottom}, Ref(P().border));
    SetBkMode(mem, TRANSPARENT);
    EnsureFonts(p, p.expanded && rc.right >= S(500));

    // Layout header and floating pill rects.
    const int hdrH = S(50), btnH = S(22), y0h = S(18) - btnH / 2, y1h = y0h + btnH;
    int rx = rc.right - S(14);
    if (g.size == ViewSize::Normal && !RadioActive() && !OnlineBrowseActive()) { p.rcExpand = {rx - S(24), y0h, rx, y1h}; rx -= S(30); }
    else p.rcExpand = {};
    if (p.doc.synced) {
        p.rcPlus = {rx - S(20), y0h, rx, y1h}; rx -= S(22);
        if (std::abs(p.userOffset) >= 0.005) { p.rcOffset = {rx - S(44), y0h, rx, y1h}; rx -= S(46); }
        else p.rcOffset = {};
        p.rcMinus = {rx - S(20), y0h, rx, y1h};
    } else {
        p.rcMinus = p.rcOffset = p.rcPlus = {};
    }
    if (p.userScrolled && p.doc.synced && g.playing == p.loadedFor && p.loadedFor != kNone) {
        int pw = S(116), ph = S(28), px = (rc.right - pw) / 2, py = rc.bottom - S(16) - ph;
        p.rcFollow = {px, py, px + pw, py + ph};
    } else {
        p.rcFollow = {};
    }

    const int pad = S(16);
    int rightLimit = (p.rcMinus.left > 0 ? p.rcMinus.left : p.rcExpand.left > 0 ? p.rcExpand.left : rc.right - pad) - S(6);
    if (rightLimit < pad) rightLimit = pad;

    HGDIOBJ old = SelectObject(mem, g.fontBold);
    DrawLabel(mem, g.fontBold, P().text, L"Lyrics", {pad, S(8), rightLimit, S(26)}, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    if (p.doc.synced) {
        SIZE titleSz{}, bSz{};
        GetTextExtentPoint32W(mem, L"Lyrics", 6, &titleSz);
        const wchar_t* badge = p.doc.wordSynced ? L"Word sync" : L"Synced";
        SelectObject(mem, p.fontBadge);
        GetTextExtentPoint32W(mem, badge, (int)wcslen(badge), &bSz);
        int bx = pad + titleSz.cx + S(8), bw = bSz.cx + S(10);
        if (bx + bw <= rightLimit) {
            RECT br{bx, S(10), bx + bw, S(25)};
            DrawBox(mem, br, S(6), MixRgb(bg, P().accent, P().dark ? 18 : 12), MixRgb(bg, P().accent, 34));
            DrawLabel(mem, p.fontBadge, P().accent, badge, br, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        }
    }

    std::wstring offText;
    if (p.rcOffset.right > p.rcOffset.left) offText = FromUtf8(lyrics::FormatOffset(p.userOffset));
    const struct { const RECT* r; const wchar_t* label; HeaderHit id; bool accent; } btns[4] = {
        {&p.rcMinus, L"\x2212", HeaderHit::Minus, false},
        {&p.rcOffset, offText.c_str(), HeaderHit::Offset, true},
        {&p.rcPlus, L"+", HeaderHit::Plus, false},
        {&p.rcExpand, nullptr, HeaderHit::Expand, false},
    };
    for (const auto& b : btns) {
        if (b.r->right <= b.r->left) continue;
        const bool hov = p.hoverHit == b.id;
        DrawBox(mem, *b.r, S(6), hov ? P().hover : MixRgb(bg, P().surface2, 70), hov ? P().accent : MixRgb(bg, P().border, 85));
        if (b.label) {
            DrawLabel(mem, p.fontBadge, b.accent ? P().accent : P().text, b.label, *b.r, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        } else {
            HGDIOBJ op = SelectObject(mem, GetStockObject(DC_PEN));
            SetDCPenColor(mem, Ref(hov ? P().accent : P().sub));
            const int cx = (b.r->left + b.r->right) / 2, cy = (b.r->top + b.r->bottom) / 2, d = S(4), a = S(3);
            const int x0 = p.expanded ? 1 : d, y0 = p.expanded ? -1 : -d;
            MoveToEx(mem, cx - d, cy + d, nullptr); LineTo(mem, cx + d, cy - d);
            MoveToEx(mem, cx + x0 - (p.expanded ? -a : a), cy + y0, nullptr); LineTo(mem, cx + x0, cy + y0);
            LineTo(mem, cx + x0, cy + y0 + (p.expanded ? -a : a));
            MoveToEx(mem, cx - x0 + (p.expanded ? -a : a), cy - y0, nullptr); LineTo(mem, cx - x0, cy - y0);
            LineTo(mem, cx - x0, cy - y0 - (p.expanded ? -a : a));
            SelectObject(mem, op);
        }
    }

    std::wstring song = p.loadedFor != kNone && p.loadedFor < g_lib.Count()
                            ? FormatTitle(L"%title%[ \x00B7 %artist%]", Lookup(p.loadedFor, false))
                            : L"";
    DrawLabel(mem, g.font, P().sub, song.c_str(), {pad, S(27), rc.right - pad, S(45)},
              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    FillSolid(mem, {pad, hdrH - 1, rc.right - pad, hdrH}, Ref(MixRgb(bg, P().border, 80)));

    RECT body{0, hdrH, rc.right, rc.bottom};
    const int savedClip = SaveDC(mem);
    IntersectClipRect(mem, body.left, body.top, body.right, body.bottom);

    if (p.visual.empty()) {
        const wchar_t* hint = g.playing == kNone
                                  ? L"Lyrics show here."
                                  : p.loading ? (p.cancel ? L"Looking for lyrics..." : L"")
                                              : (online::AnyLyricsSource()
                                                     ? L"No lyrics found.\n\nAdd them in Alt+Enter or a .lrc file."
                                                     : L"No lyrics.\n\nEnable LrcLib in Preferences \x25B8 Online for synced lyrics.");
        DrawLabel(mem, g.font, P().sub, hint, {pad, body.top + S(28), rc.right - pad, rc.bottom}, DT_CENTER | DT_WORDBREAK);
    } else {
        LayoutLines(p, mem, rc.right);
        ClampScroll(p);
        const int y0 = body.top + S(p.doc.synced ? 40 : 14) - (int)std::llround(p.scroll);
        const int colX = p.layoutColX, colW = p.layoutColW, textX = p.doc.synced ? colX + S(14) : colX;
        const bool isLive = p.doc.synced && g.playing == p.loadedFor && p.loadedFor != kNone;

        if (isLive && p.live.activeFirst >= 0 && p.live.activeLast < (int)p.visual.size()) {
            int cTop = y0 + p.visual[p.live.activeFirst].top - S(6);
            int cBot = y0 + p.visual[p.live.activeLast].top + p.visual[p.live.activeLast].height + S(6);
            if (cBot >= body.top && cTop <= body.bottom) {
                Rgb cardBg = MixRgb(bg, P().accent, P().dark ? 11 : 8);
                DrawBox(mem, {colX - S(4), cTop, colX + colW + S(4), cBot}, S(8), cardBg, cardBg);
                int bx = colX + S(3), bw = S(3) > 2 ? S(3) : 2, bt = cTop + S(6), bb = cBot - S(6);
                if (bb > bt) {
                    FillSolid(mem, {bx, bt, bx + bw, bb}, Ref(MixRgb(bg, P().accent, 26)));
                    int fh = (int)((bb - bt) * p.live.lineProgress + 0.5);
                    if (fh < S(3)) fh = S(3);
                    FillSolid(mem, {bx, bt, bx + bw, bt + fh < bb ? bt + fh : bb}, Ref(P().accent));
                }
            }
        }

        if (isLive && p.live.inBreak && p.live.breakAnchor >= 0 && p.live.breakAnchor < (int)p.visual.size()) {
            const VisualLine& anchor = p.visual[p.live.breakAnchor];
            int dotCy = anchor.breakAbove ? (y0 + anchor.breakTop + S(p.layoutLarge ? 16 : 13)) : (y0 + anchor.top - S(12));
            if (dotCy + S(12) >= body.top && dotCy - S(12) <= body.bottom) {
                const int baseR = S(p.layoutLarge ? 5 : 4) > 3 ? S(p.layoutLarge ? 5 : 4) : 3;
                const int step = S(p.layoutLarge ? 18 : 14);
                for (int d = 0; d < 3; ++d) {
                    double loc = (p.live.breakProgress - d / 3.0) * 3.0;
                    if (loc < 0.0) loc = 0.0; else if (loc > 1.0) loc = 1.0;
                    Rgb col = loc > 0.01 ? MixRgb(bg, P().accent, (int)(26 + loc * 74)) : MixRgb(bg, P().sub, 34);
                    DrawDot(mem, textX + baseR + d * step, dotCy, baseR + (loc > 0.15 && loc < 0.95 ? 1 : 0), col);
                }
            }
        }

        SelectObject(mem, p.doc.synced ? p.fontSync : p.fontPlain);
        for (int i = 0; i < (int)p.visual.size(); ++i) {
            const VisualLine& vl = p.visual[i];
            if (p.doc.lines[i].instrumental) continue;
            const int top = y0 + vl.top;
            if (top + vl.height + S(8) < body.top || top - S(8) > body.bottom) continue;

            const bool isActive = isLive && i >= p.live.activeFirst && i <= p.live.activeLast;
            const bool isHovered = isLive && i == p.hoverLine;
            const int passedLimit = p.live.activeFirst >= 0 ? p.live.activeFirst : p.live.breakAnchor;
            const bool isPassed = isLive && passedLimit >= 0 && i < passedLimit;

            if (isHovered && !isActive) {
                Rgb hovBg = MixRgb(bg, P().hover, 85);
                DrawBox(mem, {colX - S(4), top - S(4), colX + colW + S(4), top + vl.height + S(4)}, S(6), hovBg, hovBg);
            }

            if (isActive && p.doc.lines[i].wordCount > 0) {
                DrawWordSyncedLine(p, mem, vl, (size_t)i, textX, top, bg);
            } else {
                Rgb col = !p.doc.synced ? P().text : (isActive || isHovered) ? P().text
                          : isPassed ? MixRgb(bg, P().sub, 62) : MixRgb(bg, P().text, 70);
                SetTextColor(mem, Ref(col));
                const wchar_t* base = p.widePool.c_str() + vl.textOff;
                for (uint32_t r = 0; r < vl.rowCount; ++r) {
                    const RowSpan& row = p.allRows[vl.rowStart + r];
                    if (row.len > 0) ExtTextOutW(mem, textX, top + row.y, 0, nullptr, base + row.start, row.len, nullptr);
                }
            }

            if (isHovered && p.doc.lines[i].time >= 0.0) {
                std::wstring stamp = FromUtf8(lyrics::FormatTimestamp(p.doc.lines[i].time));
                SelectObject(mem, p.fontBadge);
                SIZE ts{};
                GetTextExtentPoint32W(mem, stamp.c_str(), (int)stamp.size(), &ts);
                RECT tr{colX + colW - ts.cx - S(8), top + S(1), colX + colW, top + ts.cy + S(5)};
                DrawBox(mem, tr, S(5), MixRgb(bg, P().surface2, 85), MixRgb(bg, P().border, 85));
                DrawLabel(mem, p.fontBadge, P().sub, stamp.c_str(), tr, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
                SelectObject(mem, p.fontSync);
            }
        }

        if (!p.source.empty()) {
            std::wstring credit = L"Lyrics from " + p.source;
            DrawLabel(mem, g.font, P().sub, credit.c_str(), {textX, y0 + p.contentHeight + S(10), colX + colW, y0 + p.contentHeight + S(30)},
                      DT_SINGLELINE | DT_END_ELLIPSIS | DT_LEFT);
        }

        int fh = (int)(body.bottom - body.top) / 4;
        if (fh > S(28)) fh = S(28);
        if (fh >= 4) {
            if (!p.fadeStrip || p.fadeBg != bg || p.fadeH != fh) {
                if (p.fadeStrip) { DeleteObject(p.fadeStrip); p.fadeStrip = nullptr; }
                BITMAPINFO bi{};
                bi.bmiHeader = {sizeof(bi.bmiHeader), 1, -2 * fh, 1, 32, BI_RGB};
                void* bits = nullptr;
                p.fadeStrip = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
                if (p.fadeStrip && bits) {
                    auto* px = static_cast<uint32_t*>(bits);
                    const uint32_t cr = (bg >> 16) & 0xFF, cg = (bg >> 8) & 0xFF, cb = bg & 0xFF;
                    const uint32_t denom = (uint32_t)((fh - 1) * (fh - 1));
                    for (int y = 0; y < fh; ++y) {
                        uint32_t inv = (uint32_t)(fh - 1 - y);
                        uint32_t aT = denom ? inv * inv * 255 / denom : 255;
                        uint32_t aB = denom ? (uint32_t)y * (uint32_t)y * 255 / denom : 255;
                        px[y] = (aT << 24) | ((cr * aT / 255) << 16) | ((cg * aT / 255) << 8) | (cb * aT / 255);
                        px[fh + y] = (aB << 24) | ((cr * aB / 255) << 16) | ((cg * aB / 255) << 8) | (cb * aB / 255);
                    }
                    p.fadeBg = bg;
                    p.fadeH = fh;
                }
            }
            if (p.fadeStrip) {
                if (HDC src = CreateCompatibleDC(mem)) {
                    HGDIOBJ ob = SelectObject(src, p.fadeStrip);
                    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
                    int x = body.left + 1, w = (int)body.right - x;
                    if (w > 0) {
                        GdiAlphaBlend(mem, x, body.top, w, fh, src, 0, 0, 1, fh, bf);
                        GdiAlphaBlend(mem, x, body.bottom - fh, w, fh, src, 0, fh, 1, fh, bf);
                    }
                    SelectObject(src, ob);
                    DeleteDC(src);
                }
            }
        }

        if (p.rcFollow.right > p.rcFollow.left) {
            const bool hov = p.hoverHit == HeaderHit::Follow;
            DrawBox(mem, p.rcFollow, S(14), hov ? P().hover : P().surface2, hov ? P().accent : P().border);
            int dotR = S(3) > 3 ? S(3) : 3;
            DrawDot(mem, p.rcFollow.left + S(15), (p.rcFollow.top + p.rcFollow.bottom) / 2, dotR, P().accent);
            DrawLabel(mem, p.fontBadge, P().text, L"Sync to song",
                      {p.rcFollow.left + S(15) + dotR + S(6), p.rcFollow.top, p.rcFollow.right - S(8), p.rcFollow.bottom},
                      DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        }
    }

    if (savedClip) RestoreDC(mem, savedClip);
    SelectObject(mem, old);
}

int LineAtClientY(const Panel& p, int clientY) {
    if (clientY < S(50) || p.visual.empty()) return -1;
    const int y = clientY - S(50) - S(p.doc.synced ? 40 : 14) + (int)std::llround(p.scroll);
    for (int i = 0; i < (int)p.visual.size(); ++i)
        if (!p.doc.lines[i].instrumental && y >= p.visual[i].top - S(4) && y < p.visual[i].top + p.visual[i].height + S(6))
            return i;
    return -1;
}

HeaderHit HitControl(const Panel& p, POINT pt) {
    if (PtInRect(&p.rcFollow, pt)) return HeaderHit::Follow;
    if (PtInRect(&p.rcExpand, pt)) return HeaderHit::Expand;
    if (PtInRect(&p.rcMinus, pt)) return HeaderHit::Minus;
    if (PtInRect(&p.rcOffset, pt)) return HeaderHit::Offset;
    if (PtInRect(&p.rcPlus, pt)) return HeaderHit::Plus;
    return HeaderHit::None;
}

void ShowLyricsMenu(Panel& p, POINT screen, int hitLine) {
    const bool fetched = !p.fetched.empty() && p.loadedFor != kNone && g_lib.Contains(p.loadedFor);
    const std::wstring path = fetched ? g_lib.Path(p.loadedFor) : std::wstring();

    HMENU menu = CreatePopupMenu();
    if (hitLine >= 0 && hitLine < (int)p.visual.size() && p.visual[hitLine].textLen > 0)
        AppendMenuW(menu, MF_STRING, 10, L"Copy &line");
    AppendMenuW(menu, MF_STRING | (p.visual.empty() ? MF_GRAYED : 0), 11, L"&Copy all lyrics");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (g.size == ViewSize::Normal && !RadioActive())
        AppendMenuW(menu, MF_STRING, 12, p.expanded ? L"&Collapse lyrics" : L"&Expand lyrics");
    if (p.doc.synced) {
        AppendMenuW(menu, MF_STRING, 13, L"Earlier (+0.25 s)");
        AppendMenuW(menu, MF_STRING, 14, L"Later (-0.25 s)");
        if (std::abs(p.userOffset) >= 0.005) AppendMenuW(menu, MF_STRING, 15, L"&Reset timing");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (fetched && CanWriteTags(path) ? 0 : MF_GRAYED), 1, L"Save lyrics to &tags");
    AppendMenuW(menu, MF_STRING | (fetched && !IsSubtrack(path) ? 0 : MF_GRAYED), 2, L"Save as .&lrc file");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 20, L"&Online lyrics settings...");

    int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, p.hwnd, nullptr);
    DestroyMenu(menu);

    if (cmd == 1 || cmd == 2) {
        std::string payload = p.doc.synced && std::abs(p.userOffset) >= 0.005
                                  ? lyrics::ApplyOffsetToLrc(p.fetched, p.userOffset)
                                  : p.fetched;
        if (cmd == 1) {
            std::vector<std::pair<TrackId, TagEdit>> batch;
            batch.emplace_back(p.loadedFor, TagEdit{});
            batch[0].second.lyrics = std::move(payload);
            SubmitTagWrites(batch, true, true);
        } else {
            std::wstring error;
            switch (online::WriteLrcFile(AudioFileOf(path), payload, error)) {
                case online::FolderWrite::Written:
                    g_lib.SetLyrics(p.loadedFor, CleanSearchableLyrics(payload));
                    g.dirty = true;
                    ShowMessage(L"Saved the lyrics as a .lrc file beside the song.");
                    break;
                case online::FolderWrite::Exists: ShowMessage(L"A .lrc file with this name is already there; it was kept."); break;
                case online::FolderWrite::Failed: ShowMessage(L"Couldn't save the .lrc file: " + error + L"."); break;
            }
        }
    } else if (cmd == 10 || cmd == 11) {
        std::wstring text = cmd == 10 ? p.widePool.substr(p.visual[hitLine].textOff, p.visual[hitLine].textLen)
                                      : FromUtf8(lyrics::PlainText(p.doc));
        if (!text.empty() && OpenClipboard(p.hwnd)) {
            if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
                if (auto* dst = static_cast<wchar_t*>(GlobalLock(mem))) {
                    memcpy(dst, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
                    GlobalUnlock(mem);
                    if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
                } else GlobalFree(mem);
            }
            CloseClipboard();
        }
    } else if (cmd == 12) ToggleLyricsExpanded();
    else if (cmd == 13) SetOffset(p, p.userOffset + 0.25);
    else if (cmd == 14) SetOffset(p, p.userOffset - 0.25);
    else if (cmd == 15) SetOffset(p, 0.0);
    else if (cmd == 20) ShowPreferences("online.lyrics_lrclib");
}

bool StepAnimation(Panel& p, bool& needsPaint, bool snap) {
    needsPaint = false;
    if (!p.doc.synced || p.visual.empty() || p.loadedFor != g.playing || p.layoutWidth < 0) return false;

    const ULONGLONG now = GetTickCount64();
    double dt = p.lastAnimTick ? (now - p.lastAnimTick) / 1000.0 : 0.016;
    if (dt < 0.001) dt = 0.001; else if (dt > 0.05) dt = 0.05;
    p.lastAnimTick = now;

    const double enginePos = g.engine.Position();
    const double trackDur = p.loadedFor < g_lib.Count() ? g_lib[p.loadedFor].durationMs / 1000.0 : 0.0;
    const lyrics::LiveState prev = p.live;
    p.live = lyrics::Evaluate(p.doc, enginePos, p.userOffset, trackDur);
    p.lastEffectivePos = enginePos + p.userOffset + kLeadSec;

    if (p.live.activeFirst != prev.activeFirst || p.live.activeLast != prev.activeLast ||
        p.live.inBreak != prev.inBreak || p.live.breakAnchor != prev.breakAnchor)
        needsPaint = true;

    const int progressPx = (int)(p.live.lineProgress * 60.0);
    const int breakStep = p.live.inBreak ? (int)(p.live.breakProgress * 45.0) : -1;
    if (progressPx != p.lastProgressPx || breakStep != p.lastBreakStep ||
        (p.doc.wordSynced && !g.engine.Paused() && p.live.activeFirst >= 0)) {
        p.lastProgressPx = progressPx;
        p.lastBreakStep = breakStep;
        needsPaint = true;
    }

    if (!p.userScrolled && p.live.focusLine >= 0 && p.live.focusLine < (int)p.visual.size()) {
        const VisualLine& l = p.visual[p.live.focusLine];
        int anchorY = (p.live.inBreak && l.breakAbove) ? l.breakTop + S(16) : l.top + l.height / 2;
        p.target = anchorY + S(40) - BodyHeight(p) * 0.36;
    }
    if (snap) p.scroll = p.target;
    ClampScroll(p);

    const double diff = p.target - p.scroll;
    bool gliding = std::abs(diff) >= 0.35;
    if (gliding) {
        double k = dt * 11.0;
        p.scroll += diff * (k / (1.0 + k));
        if (std::abs(p.target - p.scroll) < 0.35) { p.scroll = p.target; gliding = false; }
        needsPaint = true;
    } else {
        p.scroll = p.target;
    }
    return gliding || !g.engine.Paused();
}

LRESULT CALLBACK LyricsProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Panel& p = Pnl();
    switch (msg) {
        case WM_PAINT: DoubleBufferedPaint(h, PaintContent); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SIZE:
            p.layoutWidth = -1;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_MOUSEWHEEL:
            p.scroll -= GET_WHEEL_DELTA_WPARAM(wp) / (double)WHEEL_DELTA * S(56);
            p.target = p.scroll;
            p.userScrolled = true;
            ClampScroll(p);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        case WM_MOUSEMOVE: {
            if (!p.trackingMouse) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                TrackMouseEvent(&tme);
                p.trackingMouse = true;
            }
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            HeaderHit hit = HitControl(p, pt);
            int line = (hit == HeaderHit::None && p.doc.synced && g.playing == p.loadedFor) ? LineAtClientY(p, pt.y) : -1;
            if (hit != p.hoverHit || line != p.hoverLine) {
                p.hoverHit = hit;
                p.hoverLine = line;
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            p.trackingMouse = false;
            if (p.hoverHit != HeaderHit::None || p.hoverLine != -1) {
                p.hoverHit = HeaderHit::None;
                p.hoverLine = -1;
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDBLCLK:
            if (GET_Y_LPARAM(lp) < S(50) && g.size == ViewSize::Normal && !RadioActive()) ToggleLyricsExpanded();
            return 0;
        case WM_LBUTTONUP: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            const double step = (GetKeyState(VK_SHIFT) < 0) ? 1.0 : 0.25;
            switch (HitControl(p, pt)) {
                case HeaderHit::Expand: ToggleLyricsExpanded(); return 0;
                case HeaderHit::Minus: SetOffset(p, p.userOffset - step); return 0;
                case HeaderHit::Plus: SetOffset(p, p.userOffset + step); return 0;
                case HeaderHit::Offset: SetOffset(p, 0.0); return 0;
                case HeaderHit::Follow:
                    p.userScrolled = false;
                    p.lastAnimTick = GetTickCount64();
                    LyricsTick();
                    InvalidateRect(h, nullptr, FALSE);
                    return 0;
                case HeaderHit::None: break;
            }
            if (!p.doc.synced || g.playing != p.loadedFor || p.loadedFor == kNone) return 0;
            int idx = LineAtClientY(p, pt.y);
            if (idx >= 0 && idx < (int)p.doc.lines.size()) {
                double t = p.doc.lines[idx].time - p.userOffset;
                g.engine.Seek(t > 0.0 ? t : 0.0);
                p.userScrolled = false;
                p.lastAnimTick = GetTickCount64();
                LyricsTick();
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int hitLine = LineAtClientY(p, pt.y);
            ClientToScreen(h, &pt);
            ShowLyricsMenu(p, pt, hitLine);
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE && p.expanded) ToggleLyricsExpanded();
            return 0;
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, (p.hoverHit != HeaderHit::None ||
                                            (p.hoverLine >= 0 && p.doc.synced && g.playing == p.loadedFor))
                                               ? IDC_HAND
                                               : IDC_ARROW));
            return TRUE;
        case WM_TIMER: {
            bool paint = false;
            bool keep = StepAnimation(p, paint, false);
            if (paint) InvalidateRect(h, nullptr, FALSE);
            if (!keep && p.timerActive) { KillTimer(h, kAnimTimer); p.timerActive = false; }
            return 0;
        }
        case WM_APP_LYRICS: {
            std::unique_ptr<Loaded> r(reinterpret_cast<Loaded*>(lp));
            if (p.worker.joinable()) p.worker.join();
            p.loading = false;
            if (p.stopping || (!p.shown && !LeanLyrics()) || r->generation != p.generation || r->id != p.requested) {
                StartLoad(p);
                return 0;
            }
            p.loadedFor = r->id;
            p.doc = std::move(r->doc);
            p.source = std::move(r->source);
            p.fetched = std::move(r->fetched);
            p.userOffset = 0.0;
            for (int i = 0; i < p.offsetCount; ++i)
                if (p.trackOffsets[i].id == p.loadedFor) { p.userOffset = p.trackOffsets[i].sec; break; }
            BuildVisualLines(p);
            p.scroll = p.target = 0;
            p.live = {};
            p.lastProgressPx = p.lastBreakStep = p.hoverLine = -1;
            p.userScrolled = false;
            p.lastAnimTick = GetTickCount64();
            RECT rc{};
            if (GetClientRect(h, &rc) && rc.right > 0) {
                if (HDC dc = GetDC(h)) { LayoutLines(p, dc, rc.right); ReleaseDC(h, dc); }
                bool dummy = false;
                StepAnimation(p, dummy, true);
            }
            InvalidateRect(h, nullptr, FALSE);
            LyricsTick();
            return 0;
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

std::vector<std::pair<double, std::wstring>> ParseLyrics(const std::wstring& text, bool& synced) {
    lyrics::Document doc = lyrics::Parse(ToUtf8(text));
    synced = doc.synced;
    std::vector<std::pair<double, std::wstring>> out;
    out.reserve(doc.lines.size());
    for (size_t i = 0; i < doc.lines.size(); ++i) out.emplace_back(doc.lines[i].time, FromUtf8(doc.LineText(i)));
    return out;
}

void CreateLyricsPanel(HWND parent) {
    Panel& p = Pnl();
    RegisterAppClass(kLyricsClass, LyricsProc, CS_DBLCLKS, false);
    p.stopping = p.expanded = false;
    p.requested = p.loadedFor = kNone;
    p.shown = IniInt(L"Window", L"Lyrics", 0) != 0;
    p.hwnd = CreateWindowExW(0, kLyricsClass, L"Lyrics", WS_CHILD | (p.shown ? WS_VISIBLE : 0), 0, 0, 0, 0, parent,
                             (HMENU)(INT_PTR)IDC_LYRICS, g.inst, nullptr);
}

bool LyricsPanelShown() { return g_panel && g_panel->hwnd && g_panel->shown; }
bool LyricsExpanded() { return g_panel && g_panel->shown && g_panel->expanded; }
int LyricsPanelWidth() {
    if (!LyricsPanelShown()) return 0;
    int w = g.layout.sideWidth;
    if (w < 180) w = 180; else if (w > 480) w = 480;
    return S(w);
}

void ToggleLyricsExpanded() {
    if (!LyricsPanelShown() && !LeanLyrics()) return;
    Panel& p = Pnl();
    p.expanded = !p.expanded;
    p.layoutWidth = -1;
    Layout();
    InvalidateRect(p.hwnd, nullptr, FALSE);
}

void ToggleLyricsPanel() {
    Panel& p = Pnl();
    p.shown = !p.shown;
    if (!p.shown) {
        p.expanded = false;
        p.requested = p.loadedFor = kNone;
        ResetLyrics(p, false);
    }
    IniWrite(L"Window", L"Lyrics", p.shown ? L"1" : L"0");
    ShowWindow(p.hwnd, p.shown ? SW_SHOWNA : SW_HIDE);
    Layout();
    LyricsTrackChanged();
}

void LyricsLibraryChanged() {
    if (!g_panel || !g_panel->hwnd) return;
    g_panel->requested = g_panel->loadedFor = kNone;
    ResetLyrics(*g_panel, true);
}

void LyricsSourcesChanged() {
    if (!LyricsPanelShown() && !LeanLyrics()) return;
    Panel& p = Pnl();
    if (!p.doc.Empty() && p.doc.synced && p.fetched.empty()) return;
    p.requested = kNone;
    LyricsTrackChanged();
}

void LyricsTrackChanged() {
    if (!LyricsPanelShown() && !LeanLyrics()) return;
    Panel& p = Pnl();
    if (g.playing == p.requested) return;
    p.requested = p.loadedFor = g.playing;
    ResetLyrics(p, false);
    InvalidateRect(p.hwnd, nullptr, FALSE);
    if (g.playing != kNone) StartLoad(p);
}

void StopLyrics() {
    if (!g_panel) return;
    Panel& p = *g_panel;
    p.stopping = true;
    if (p.timerActive && p.hwnd) KillTimer(p.hwnd, kAnimTimer);
    p.timerActive = false;
    if (p.cancel) p.cancel->Stop();
    p.source.clear();
    p.fetched.clear();
    if (p.worker.joinable()) p.worker.join();
    MSG message;
    while (p.hwnd && PeekMessageW(&message, p.hwnd, WM_APP_LYRICS, WM_APP_LYRICS, PM_REMOVE))
        delete reinterpret_cast<Loaded*>(message.lParam);
    p.loading = false;
    DestroyGdi(p);
}

bool LyricsReadyFor(TrackId id, const std::wstring& line) {
    if (!g_panel) return false;
    Panel& p = *g_panel;
    if (p.requested != id || p.loadedFor != id || p.loading) return false;
    for (const VisualLine& v : p.visual)
        if (v.textLen == line.size() && p.widePool.compare(v.textOff, v.textLen, line) == 0) return true;
    return false;
}

void LyricsTick() {
    if (!LyricsPanelShown() && !LeanLyrics()) return;
    LyricsTrackChanged();
    Panel& p = Pnl();
    if (!p.doc.synced || p.visual.empty() || p.loadedFor != g.playing) {
        if (p.timerActive && p.hwnd) KillTimer(p.hwnd, kAnimTimer);
        p.timerActive = false;
        return;
    }
    if (p.layoutWidth < 0) {
        InvalidateRect(p.hwnd, nullptr, FALSE);
        return;
    }
    bool paint = false;
    bool keep = StepAnimation(p, paint, false);
    if (paint) InvalidateRect(p.hwnd, nullptr, FALSE);
    if (keep) {
        const bool fast = std::abs(p.target - p.scroll) >= 0.35 || p.doc.wordSynced || p.live.inBreak;
        SetTimer(p.hwnd, kAnimTimer, fast ? 16 : 33, nullptr);
        p.timerActive = true;
    } else if (p.timerActive) {
        KillTimer(p.hwnd, kAnimTimer);
        p.timerActive = false;
    }
}

void LyricsTheme() {
    if (!g_panel) return;
    DestroyGdi(*g_panel);
    if (g_panel->hwnd) InvalidateRect(g_panel->hwnd, nullptr, FALSE);
}

}  // namespace app
