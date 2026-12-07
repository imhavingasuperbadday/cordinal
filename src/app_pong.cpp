// Circle Pong window on Windows (View ▸ Games and stats ▸ Circle Pong...).
//
// Lightweight modeless window: holds only a null pointer when closed (zero timers, zero GDI
// objects, zero heap allocations, zero disk I/O). Closing destroys the backbuffer and fonts,
// frees all game state, and trims unused pages back to Windows.
#include "app_pong.h"
#include "app.h"
#include "pong.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace app {

namespace {

const wchar_t kPongClass[] = L"CordinalPong";
constexpr UINT_PTR kPongTimer = 1;
constexpr UINT kFrameMs = 10;  // pairs with QPC sub-ms dt to avoid 15.6 ms staircase jitter

struct Btn {
    RECT r{};
    int id = 0;
    const wchar_t* label = nullptr;
    bool primary = false;
    bool visible = false;
};
enum : int { kBtnNew = 1, kBtnPause = 2, kBtnPlayAgain = 3 };

// Distinct opponent color with strong contrast against the active theme and the player's accent.
Rgb OpponentColor(const Palette& p) {
    const int ar = (int)((p.accent >> 16) & 0xFF);
    const int ag = (int)((p.accent >> 8) & 0xFF);
    const int ab = (int)(p.accent & 0xFF);
    const bool accentIsRed = ar > ag + 45 && ar > ab + 45;
    if (accentIsRed) return p.dark ? 0x4ECDC4u : 0x0E7C7Bu;
    return p.dark ? 0xF2746Au : 0xCC4452u;
}

Rgb MixRgb(Rgb a, Rgb b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    auto ch = [&](int shift) -> uint32_t {
        const float ca = (float)((a >> shift) & 0xFF);
        const float cb = (float)((b >> shift) & 0xFF);
        return (uint32_t)std::clamp((int)std::lround(ca + (cb - ca) * t), 0, 255);
    };
    return (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

inline void BlendPixel(uint32_t& dst, Rgb rgb, float alpha) {
    if (alpha <= 0.002f) return;
    if (alpha >= 0.998f) {
        dst = 0xFF000000u | (rgb & 0xFFFFFFu);
        return;
    }
    const int a = (int)(alpha * 256.0f + 0.5f);
    const int inv = 256 - a;
    const int sr = (int)((rgb >> 16) & 0xFF), sg = (int)((rgb >> 8) & 0xFF), sb = (int)(rgb & 0xFF);
    const int dr = (int)((dst >> 16) & 0xFF), dg = (int)((dst >> 8) & 0xFF), db = (int)(dst & 0xFF);
    const uint32_t red = (uint32_t)((sr * a + dr * inv) >> 8);
    const uint32_t grn = (uint32_t)((sg * a + dg * inv) >> 8);
    const uint32_t blu = (uint32_t)((sb * a + db * inv) >> 8);
    dst = 0xFF000000u | (red << 16) | (grn << 8) | blu;
}

void DrawDiscAA(uint32_t* px, int w, int h, float cx, float cy, float radius, Rgb rgb, float alpha) {
    if (alpha <= 0.002f || radius <= 0.0f) return;
    const int x0 = std::max(0, (int)std::floor(cx - radius - 1.5f));
    const int x1 = std::min(w - 1, (int)std::ceil(cx + radius + 1.5f));
    const int y0 = std::max(0, (int)std::floor(cy - radius - 1.5f));
    const int y1 = std::min(h - 1, (int)std::ceil(cy + radius + 1.5f));
    const float rOuter2 = (radius + 1.2f) * (radius + 1.2f);
    const float rInner = std::max(0.0f, radius - 1.2f);
    const float rInner2 = rInner * rInner;
    const bool opaque = alpha >= 0.998f;
    const uint32_t solid = 0xFF000000u | (rgb & 0xFFFFFFu);
    for (int y = y0; y <= y1; ++y) {
        const float dy = (float)y + 0.5f - cy;
        const float dy2 = dy * dy;
        if (dy2 >= rOuter2) continue;
        uint32_t* row = px + (size_t)y * (size_t)w;
        // Fast path: fill the solid interior chord directly without per-pixel sqrt.
        int fillL = x1 + 1, fillR = x0 - 1;
        if (opaque && dy2 < rInner2) {
            const float span = std::sqrt(rInner2 - dy2);
            fillL = std::max(x0, (int)std::ceil(cx - span));
            fillR = std::min(x1, (int)std::floor(cx + span - 1.0f));
            if (fillL <= fillR) std::fill_n(row + fillL, fillR - fillL + 1, solid);
        }
        auto blendEdge = [&](int start, int end) {
            for (int x = start; x <= end; ++x) {
                const float dx = (float)x + 0.5f - cx;
                const float d2 = dx * dx + dy2;
                if (d2 >= rOuter2) continue;
                const float cov = std::clamp(radius + 0.5f - std::sqrt(d2), 0.0f, 1.0f);
                if (cov > 0.0f) BlendPixel(row[x], rgb, cov * alpha);
            }
        };
        if (fillL <= fillR) {
            blendEdge(x0, fillL - 1);
            blendEdge(fillR + 1, x1);
        } else {
            blendEdge(x0, x1);
        }
    }
}

void DrawRingAA(uint32_t* px, int w, int h, float cx, float cy, float radius, float halfW, Rgb rgb, float alpha) {
    if (alpha <= 0.002f) return;
    const float rMax = radius + halfW + 1.5f;
    const float rMin = std::max(0.0f, radius - halfW - 1.5f);
    const float rMax2 = rMax * rMax, rMin2 = rMin * rMin;
    const int x0 = std::max(0, (int)std::floor(cx - rMax));
    const int x1 = std::min(w - 1, (int)std::ceil(cx + rMax));
    const int y0 = std::max(0, (int)std::floor(cy - rMax));
    const int y1 = std::min(h - 1, (int)std::ceil(cy + rMax));
    for (int y = y0; y <= y1; ++y) {
        const float dy = (float)y + 0.5f - cy;
        const float dy2 = dy * dy;
        uint32_t* row = px + (size_t)y * (size_t)w;
        for (int x = x0; x <= x1; ++x) {
            const float dx = (float)x + 0.5f - cx;
            const float d2 = dx * dx + dy2;
            if (d2 > rMax2 || d2 < rMin2) continue;
            const float d = std::fabs(std::sqrt(d2) - radius) - halfW;
            const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f) BlendPixel(row[x], rgb, cov * alpha);
        }
    }
}

// Draws a rounded circular arc paddle at radius `ringR`, half-thickness `halfThick`, spanning
// `centerAngle +/- halfArc`, with tight arc bounding box + smooth SDF anti-aliasing.
void DrawPaddleArcAA(uint32_t* px, int w, int h, float cx, float cy, float ringR, float halfThick,
                     float centerAngle, float halfArc, Rgb rgb, float alpha) {
    const float rMax = ringR + halfThick + 2.0f;
    const float rMin = std::max(0.0f, ringR - halfThick - 2.0f);
    const float rMax2 = rMax * rMax, rMin2 = rMin * rMin;
    const float spanPad = halfArc + (halfThick + 3.0f) / std::max(1.0f, ringR);
    // Compute tight bounding box from arc endpoints, center, and any crossed cardinal angles.
    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
    auto includeAngle = [&](float a) {
        const float ca = std::cos(a), sa = std::sin(a);
        for (float rr : {rMin, rMax}) {
            const float pxp = cx + ca * rr, pyp = cy + sa * rr;
            minX = std::min(minX, pxp);
            maxX = std::max(maxX, pxp);
            minY = std::min(minY, pyp);
            maxY = std::max(maxY, pyp);
        }
    };
    includeAngle(centerAngle);
    includeAngle(centerAngle - spanPad);
    includeAngle(centerAngle + spanPad);
    for (float card : {0.0f, pong::kPi * 0.5f, -pong::kPi * 0.5f, pong::kPi})
        if (std::fabs(pong::AngleDiff(centerAngle, card)) <= spanPad) includeAngle(card);

    const int x0 = std::max(0, (int)std::floor(minX) - 1);
    const int x1 = std::min(w - 1, (int)std::ceil(maxX) + 1);
    const int y0 = std::max(0, (int)std::floor(minY) - 1);
    const int y1 = std::min(h - 1, (int)std::ceil(maxY) + 1);
    const float arcLimit = std::max(0.01f, halfArc - halfThick / std::max(1.0f, ringR));
    const float dirX = std::cos(centerAngle), dirY = std::sin(centerAngle);
    const float minCos = std::cos(std::min(pong::kPi, spanPad + 0.04f));
    for (int y = y0; y <= y1; ++y) {
        const float dy = (float)y + 0.5f - cy;
        const float dy2 = dy * dy;
        uint32_t* row = px + (size_t)y * (size_t)w;
        for (int x = x0; x <= x1; ++x) {
            const float dx = (float)x + 0.5f - cx;
            const float d2 = dx * dx + dy2;
            if (d2 > rMax2 || d2 < rMin2) continue;
            const float r = std::sqrt(d2);
            if (dx * dirX + dy * dirY < r * minCos) continue;
            const float ang = std::atan2(dy, dx);
            const float aDiff = std::fabs(pong::AngleDiff(centerAngle, ang));
            if (aDiff > spanPad) continue;
            const float radD = r - ringR;
            const float arcExcess = std::max(0.0f, aDiff - arcLimit) * ringR;
            const float sdf = std::hypot(radD, arcExcess) - halfThick;
            const float cov = std::clamp(0.5f - sdf, 0.0f, 1.0f);
            if (cov > 0.0f) BlendPixel(row[x], rgb, cov * alpha);
        }
    }
}

void DrawLineAA(uint32_t* px, int w, int h, float x1, float y1, float x2, float y2, float halfW, Rgb rgb, float alpha) {
    const float pad = halfW + 2.0f;
    const int bx0 = std::max(0, (int)std::floor(std::min(x1, x2) - pad));
    const int bx1 = std::min(w - 1, (int)std::ceil(std::max(x1, x2) + pad));
    const int by0 = std::max(0, (int)std::floor(std::min(y1, y2) - pad));
    const int by1 = std::min(h - 1, (int)std::ceil(std::max(y1, y2) + pad));
    const float vx = x2 - x1, vy = y2 - y1;
    const float len2 = std::max(1e-4f, vx * vx + vy * vy);
    for (int y = by0; y <= by1; ++y) {
        const float py = (float)y + 0.5f - y1;
        uint32_t* row = px + (size_t)y * (size_t)w;
        for (int x = bx0; x <= bx1; ++x) {
            const float pxRel = (float)x + 0.5f - x1;
            const float t = std::clamp((pxRel * vx + py * vy) / len2, 0.0f, 1.0f);
            const float d = std::hypot(pxRel - vx * t, py - vy * t) - halfW;
            const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f) BlendPixel(row[x], rgb, cov * alpha);
        }
    }
}

struct PongWin {
    HWND hwnd = nullptr;
    HFONT fontTitle = nullptr;
    HFONT fontBold = nullptr;
    HFONT fontSmall = nullptr;

    HDC memDc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ oldBmp = nullptr;
    uint32_t* pixels = nullptr;
    int bufW = 0, bufH = 0;

    pong::Game game{};
    uint32_t matchCount = 0;
    int64_t lastQpc = 0;
    double qpcInvFreq = 0.0;
    bool timerOn = false;
    bool keyLeft = false;
    bool keyRight = false;
    bool pointerActive = false;
    float pointerAngle = pong::kBottomAngle;

    float arenaCx = 0, arenaCy = 0, arenaR = 0;
    Btn buttons[3]{};
    int hotBtn = 0, pressedBtn = 0;

    ~PongWin() { ReleaseGdi(); }

    void ReleaseBuffer() {
        if (memDc && oldBmp) SelectObject(memDc, oldBmp);
        oldBmp = nullptr;
        if (dib) DeleteObject(dib);
        dib = nullptr;
        if (memDc) DeleteDC(memDc);
        memDc = nullptr;
        pixels = nullptr;
        bufW = bufH = 0;
    }

    void ReleaseFonts() {
        for (HFONT* f : {&fontTitle, &fontBold, &fontSmall}) {
            if (*f) DeleteObject(*f);
            *f = nullptr;
        }
    }

    void ReleaseGdi() {
        ReleaseBuffer();
        ReleaseFonts();
    }

    void EnsureFonts() {
        ReleaseFonts();
        LOGFONTW lf{};
        GetObjectW(g.font, sizeof(lf), &lf);
        const LONG base = lf.lfHeight;
        lf.lfWeight = FW_SEMIBOLD;
        lf.lfHeight = base * 15 / 9;
        fontTitle = CreateFontIndirectW(&lf);
        lf.lfHeight = base * 11 / 9;
        fontBold = CreateFontIndirectW(&lf);
        lf.lfWeight = FW_NORMAL;
        lf.lfHeight = base * 9 / 10;
        fontSmall = CreateFontIndirectW(&lf);
    }

    bool EnsureBuffer(HDC refDc, int w, int h) {
        if (w <= 0 || h <= 0) return false;
        if (dib && bufW == w && bufH == h) return true;
        ReleaseBuffer();
        memDc = CreateCompatibleDC(refDc);
        if (!memDc) return false;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;  // top-down 32-bit BGRX
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dib = CreateDIBSection(memDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            ReleaseBuffer();
            return false;
        }
        oldBmp = SelectObject(memDc, dib);
        pixels = static_cast<uint32_t*>(bits);
        bufW = w;
        bufH = h;
        return true;
    }

    void ResetClock() {
        LARGE_INTEGER now{}, freq{};
        if (qpcInvFreq <= 0.0 && QueryPerformanceFrequency(&freq) && freq.QuadPart > 0)
            qpcInvFreq = 1.0 / (double)freq.QuadPart;
        QueryPerformanceCounter(&now);
        lastQpc = now.QuadPart;
    }

    float StepClock() {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        if (lastQpc == 0 || qpcInvFreq <= 0.0) {
            ResetClock();
            return 0.016f;
        }
        const float dt = (float)((double)(now.QuadPart - lastQpc) * qpcInvFreq);
        lastQpc = now.QuadPart;
        return std::clamp(dt, 0.0005f, 0.04f);
    }

    void SetRunningTimer(bool on) {
        if (!hwnd || timerOn == on) return;
        if (on) {
            ResetClock();
            SetTimer(hwnd, kPongTimer, kFrameMs, nullptr);
        } else {
            KillTimer(hwnd, kPongTimer);
        }
        timerOn = on;
    }

    void StartNewMatch() {
        ++matchCount;
        const uint32_t salt = (uint32_t)GetTickCount64() ^ (matchCount * 0x9E3779B1u) ^ g.rng();
        game.NewMatch(g.pongCollision, salt);
        ResetClock();
        UpdateButtonsLayout();
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
    }

    void UpdateButtonsLayout() {
        RECT cr{};
        if (hwnd) GetClientRect(hwnd, &cr);
        const int w = cr.right, h = cr.bottom;
        const int topH = S(50), botH = S(52);
        const int availH = std::max(S(140), h - topH - botH);
        const int availW = std::max(S(140), w - S(16));
        arenaR = (float)std::min(availW, availH) * 0.482f;
        arenaCx = (float)w * 0.5f;
        arenaCy = (float)topH + (float)availH * 0.5f;

        const int bw = S(94), bh = S(26), gap = S(8);
        const int by = h - botH + S(4);
        const int startX = (w - (bw * 2 + gap)) / 2;
        buttons[0] = {{startX, by, startX + bw, by + bh}, kBtnNew, L"New match", false, true};
        buttons[1] = {{startX + bw + gap, by, startX + bw * 2 + gap, by + bh},
                      kBtnPause, game.paused ? L"Resume" : L"Pause", false, game.phase != pong::Phase::MatchOver};
        const int pw = S(116), ph = S(32);
        const int px = (w - pw) / 2, py = (int)arenaCy + S(32);
        buttons[2] = {{px, py, px + pw, py + ph}, kBtnPlayAgain, L"Play again", true, game.phase == pong::Phase::MatchOver};
    }

    int HitButton(POINT pt) const {
        for (const Btn& b : buttons)
            if (b.visible && PtInRect(&b.r, pt)) return b.id;
        return 0;
    }

    void Paint(HDC dc) {
        RECT cr{};
        GetClientRect(hwnd, &cr);
        const int w = cr.right, h = cr.bottom;
        if (!EnsureBuffer(dc, w, h)) return;
        UpdateButtonsLayout();

        const Palette& p = P();
        const Rgb aiRgb = OpponentColor(p);
        const int topH = S(50);

        // 1. Fill window background & top HUD band directly in the DIB.
        const uint32_t bgPx = 0xFF000000u | (p.bg & 0xFFFFFFu);
        const uint32_t surfPx = 0xFF000000u | (p.surface & 0xFFFFFFu);
        const uint32_t borderPx = 0xFF000000u | (p.border & 0xFFFFFFu);
        const int splitY = std::clamp(topH, 0, h);
        for (int y = 0; y < h; ++y) {
            uint32_t fill = y < splitY ? surfPx : (y == splitY ? borderPx : bgPx);
            std::fill_n(pixels + (size_t)y * (size_t)w, w, fill);
        }

        // 2. Arena circle fill, subtle inner guide, outer boundary rim.
        const Rgb arenaFill = p.dark ? MixRgb(p.surface, p.bg, 0.35f) : p.surface;
        DrawDiscAA(pixels, w, h, arenaCx, arenaCy, arenaR, arenaFill, 1.0f);
        DrawRingAA(pixels, w, h, arenaCx, arenaCy, arenaR * 0.50f, std::max(0.6f, (float)S(1) * 0.5f), p.border, 0.55f);
        DrawDiscAA(pixels, w, h, arenaCx, arenaCy, std::max(2.0f, (float)S(3)), p.border, 0.75f);
        DrawRingAA(pixels, w, h, arenaCx, arenaCy, arenaR, std::max(1.0f, (float)S(2) * 0.75f),
                   MixRgb(p.border, p.sub, 0.45f), 0.92f);

        // 3. Curved paddles along the circle rim.
        const float ringR = arenaR * pong::kPaddleRadius;
        const float halfThick = std::max(3.5f, arenaR * pong::kPaddleThickness * 0.5f);
        const Rgb playerCol = MixRgb(p.accent, 0xFFFFFFu, game.player.hitFlash * 0.45f);
        const Rgb aiCol = MixRgb(aiRgb, 0xFFFFFFu, game.ai.hitFlash * 0.45f);
        const bool overlapping = !game.collisionEnabled &&
                                 std::fabs(pong::AngleDiff(game.player.angle, game.ai.angle)) < pong::kPaddleHalfArc * 2.0f;

        DrawPaddleArcAA(pixels, w, h, arenaCx, arenaCy, ringR, halfThick, game.ai.angle, pong::kPaddleHalfArc,
                        aiCol, overlapping ? 0.82f : 1.0f);
        DrawPaddleArcAA(pixels, w, h, arenaCx, arenaCy, overlapping ? ringR - halfThick * 0.25f : ringR,
                        overlapping ? halfThick * 0.85f : halfThick, game.player.angle, pong::kPaddleHalfArc,
                        playerCol, 0.96f);

        // Subtle pointer target tick on the rim when aiming with the mouse.
        if (pointerActive && !keyLeft && !keyRight) {
            const float px0 = arenaCx + std::cos(pointerAngle) * (arenaR + (float)S(2));
            const float py0 = arenaCy + std::sin(pointerAngle) * (arenaR + (float)S(2));
            const float px1 = arenaCx + std::cos(pointerAngle) * (arenaR + (float)S(7));
            const float py1 = arenaCy + std::sin(pointerAngle) * (arenaR + (float)S(7));
            DrawLineAA(pixels, w, h, px0, py0, px1, py1, std::max(1.0f, (float)S(1) * 1.1f), p.accent, 0.55f);
        }

        // Expanding rim pulse right where a paddle strikes the ball.
        if (game.rimPulse > 0.01f) {
            const float hx = arenaCx + std::cos(game.rimPulseAngle) * ringR;
            const float hy = arenaCy + std::sin(game.rimPulseAngle) * ringR;
            const Rgb pulseCol = game.rimPulseWho == pong::Hitter::Player ? p.accent : aiRgb;
            const float pr = halfThick * (1.1f + (1.0f - game.rimPulse) * 2.4f);
            DrawRingAA(pixels, w, h, hx, hy, pr, std::max(1.0f, (float)S(1) * 1.1f), pulseCol, game.rimPulse * 0.55f);
        }

        // Contact flash when collision pushing occurs.
        if (game.bumpFlash > 0.01f) {
            const float bx = arenaCx + std::cos(game.bumpAngle) * ringR;
            const float by = arenaCy + std::sin(game.bumpAngle) * ringR;
            DrawDiscAA(pixels, w, h, bx, by, halfThick * (1.2f + game.bumpFlash * 0.9f), 0xFFFFFFu, game.bumpFlash * 0.65f);
        }

        // 4. Serve direction telegraph, ball trail, and ball.
        const float ballR = std::max(4.0f, arenaR * pong::kBallRadius);
        const Rgb ballTint = game.lastHitter == pong::Hitter::Player ? MixRgb(p.text, p.accent, 0.55f)
                             : game.lastHitter == pong::Hitter::Ai   ? MixRgb(p.text, aiRgb, 0.55f)
                                                                      : p.text;
        if (game.phase == pong::Phase::Serving) {
            const float dirX = std::cos(game.serveAngle), dirY = std::sin(game.serveAngle);
            const float len = arenaR * 0.28f;
            const float tipX = arenaCx + dirX * len, tipY = arenaCy + dirY * len;
            const Rgb arrowCol = game.lastHitter == pong::Hitter::Ai ? p.accent : aiRgb;
            DrawLineAA(pixels, w, h, arenaCx, arenaCy, tipX, tipY, std::max(1.2f, (float)S(2) * 0.8f), arrowCol, 0.72f);
            const float head = (float)S(7);
            const float lx = tipX - (dirX * 0.8f - dirY * 0.6f) * head;
            const float ly = tipY - (dirY * 0.8f + dirX * 0.6f) * head;
            const float rx = tipX - (dirX * 0.8f + dirY * 0.6f) * head;
            const float ry = tipY - (dirY * 0.8f - dirX * 0.6f) * head;
            DrawLineAA(pixels, w, h, tipX, tipY, lx, ly, std::max(1.2f, (float)S(2) * 0.8f), arrowCol, 0.72f);
            DrawLineAA(pixels, w, h, tipX, tipY, rx, ry, std::max(1.2f, (float)S(2) * 0.8f), arrowCol, 0.72f);
            DrawDiscAA(pixels, w, h, arenaCx, arenaCy, ballR, p.text, 0.95f);
        } else if (game.phase == pong::Phase::Playing) {
            for (int i = game.trailCount - 1; i >= 0; --i) {
                const float frac = 1.0f - (float)(i + 1) / (float)(pong::kTrailLen + 1);
                const float tx = arenaCx + game.trailX[i] * arenaR;
                const float ty = arenaCy + game.trailY[i] * arenaR;
                DrawDiscAA(pixels, w, h, tx, ty, ballR * (0.45f + 0.45f * frac), ballTint, frac * 0.34f);
            }
            const float bx = arenaCx + game.ballX * arenaR;
            const float by = arenaCy + game.ballY * arenaR;
            DrawDiscAA(pixels, w, h, bx, by, ballR, ballTint, 1.0f);
            DrawDiscAA(pixels, w, h, bx - ballR * 0.22f, by - ballR * 0.22f, ballR * 0.35f, 0xFFFFFFu, 0.55f);
        }

        // HUD color dots next to "You" and "AI".
        DrawDiscAA(pixels, w, h, (float)S(22), (float)S(25), (float)S(5), p.accent, 1.0f);
        DrawDiscAA(pixels, w, h, (float)(w - S(22)), (float)S(25), (float)S(5), aiRgb, 1.0f);

        // 5. GDI ClearType text & buttons on top of the DIB.
        SetBkMode(memDc, TRANSPARENT);
        auto drawStr = [&](HFONT f, const wchar_t* s, RECT r, Rgb col, UINT fmt) {
            HGDIOBJ oldF = SelectObject(memDc, f ? f : g.font);
            SetTextColor(memDc, Ref(col));
            DrawTextW(memDc, s, -1, &r, fmt | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(memDc, oldF);
        };

        // Top HUD: score + round + collision mode.
        wchar_t leftScore[48], rightScore[48], centerTop[64], centerSub[64];
        swprintf_s(leftScore, L"You  %d", game.playerScore);
        swprintf_s(rightScore, L"%d  AI", game.aiScore);
        swprintf_s(centerTop, L"Round %d / %d", std::min(game.round, pong::kTotalRounds), pong::kTotalRounds);
        swprintf_s(centerSub, L"Rally %d  \x00B7  Collision: %s", game.rally, game.collisionEnabled ? L"On" : L"Off");

        drawStr(fontTitle, leftScore, {S(34), S(6), w / 3, topH - S(6)}, p.text, DT_LEFT | DT_VCENTER);
        drawStr(fontTitle, rightScore, {w * 2 / 3, S(6), w - S(34), topH - S(6)}, p.text, DT_RIGHT | DT_VCENTER);
        drawStr(fontBold, centerTop, {w / 4, S(4), w * 3 / 4, S(26)}, p.text, DT_CENTER | DT_VCENTER);
        drawStr(fontSmall, centerSub, {w / 5, S(26), w * 4 / 5, topH - S(3)}, p.sub, DT_CENTER | DT_VCENTER);

        // Center banner for Serving / RoundOver / Paused / MatchOver.
        if (game.phase == pong::Phase::MatchOver || game.paused || game.phase == pong::Phase::RoundOver) {
            const int cw = S(240), ch = game.phase == pong::Phase::MatchOver ? S(136) : S(64);
            RECT card{(int)arenaCx - cw / 2, (int)arenaCy - ch / 2, (int)arenaCx + cw / 2, (int)arenaCy + ch / 2};
            HBRUSH br = CreateSolidBrush(Ref(p.surface2));
            HPEN pen = CreatePen(PS_SOLID, 1, Ref(p.border));
            HGDIOBJ ob = SelectObject(memDc, br), op = SelectObject(memDc, pen);
            RoundRect(memDc, card.left, card.top, card.right, card.bottom, S(10), S(10));
            SelectObject(memDc, ob);
            SelectObject(memDc, op);
            DeleteObject(br);
            DeleteObject(pen);

            if (game.phase == pong::Phase::MatchOver) {
                wchar_t head[64], detail[64];
                const bool won = game.playerScore > game.aiScore;
                swprintf_s(head, L"%s %d\x2013%d", won ? L"You win" : L"AI wins", game.playerScore, game.aiScore);
                swprintf_s(detail, L"5 rounds  \x00B7  Best rally %d", game.bestRally);
                drawStr(fontTitle, head, {card.left + S(12), card.top + S(14), card.right - S(12), card.top + S(46)},
                        won ? p.accent : aiRgb, DT_CENTER | DT_VCENTER);
                drawStr(fontSmall, detail, {card.left + S(12), card.top + S(46), card.right - S(12), card.top + S(70)},
                        p.sub, DT_CENTER | DT_VCENTER);
            } else if (game.paused) {
                drawStr(fontBold, L"Paused", {card.left + S(8), card.top + S(10), card.right - S(8), card.top + S(36)},
                        p.text, DT_CENTER | DT_VCENTER);
                drawStr(fontSmall, L"Press Space or P to resume",
                        {card.left + S(8), card.top + S(36), card.right - S(8), card.bottom - S(8)}, p.sub, DT_CENTER | DT_VCENTER);
            } else {
                wchar_t msg[64];
                swprintf_s(msg, L"%s took round %d",
                           game.lastRoundWinner == pong::Hitter::Player ? L"You" : L"AI", game.roundsPlayed);
                drawStr(fontBold, msg, {card.left + S(8), card.top + S(10), card.right - S(8), card.top + S(36)},
                        game.lastRoundWinner == pong::Hitter::Player ? p.accent : aiRgb, DT_CENTER | DT_VCENTER);
                drawStr(fontSmall, L"Next round...", {card.left + S(8), card.top + S(36), card.right - S(8), card.bottom - S(8)},
                        p.sub, DT_CENTER | DT_VCENTER);
            }
        }

        // Draw buttons.
        for (const Btn& b : buttons) {
            if (!b.visible) continue;
            const bool hot = hotBtn == b.id;
            const bool down = pressedBtn == b.id;
            const Rgb fill = b.primary ? MixRgb(p.accent, 0x000000u, down ? 0.18f : (hot ? 0.08f : 0.0f))
                                       : (down ? p.border : (hot ? p.hover : p.surface2));
            const Rgb txt = b.primary ? TextOn(p.accent) : p.text;
            HBRUSH br = CreateSolidBrush(Ref(fill));
            HPEN pen = CreatePen(PS_SOLID, 1, Ref(b.primary ? fill : p.border));
            HGDIOBJ ob = SelectObject(memDc, br), op = SelectObject(memDc, pen);
            RoundRect(memDc, b.r.left, b.r.top, b.r.right, b.r.bottom, S(6), S(6));
            SelectObject(memDc, ob);
            SelectObject(memDc, op);
            DeleteObject(br);
            DeleteObject(pen);
            drawStr(fontSmall, b.label, b.r, txt, DT_CENTER | DT_VCENTER);
        }

        // Bottom control hint.
        drawStr(fontSmall, L"A / D, Left / Right, or mouse  \x00B7  Paddle collision in Preferences",
                {S(12), h - S(20), w - S(12), h - S(3)}, p.sub, DT_CENTER | DT_VCENTER);

        BitBlt(dc, 0, 0, w, h, memDc, 0, 0, SRCCOPY);
    }

    void OnButton(int id) {
        if (id == kBtnNew || id == kBtnPlayAgain) {
            StartNewMatch();
        } else if (id == kBtnPause && game.phase != pong::Phase::MatchOver) {
            game.paused = !game.paused;
            ResetClock();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    }

    void Tick() {
        const float dt = StepClock();

        pong::Input in{};
        in.left = keyLeft;
        in.right = keyRight;
        in.hasPointer = pointerActive && !keyLeft && !keyRight;
        in.pointerAngle = pointerAngle;

        const pong::Events ev = game.Step(dt, in);
        if (ev.matchEnd) PlaySfx(game.playerScore > game.aiScore ? Sfx::Milestone : Sfx::Oops);
        else if (ev.roundEnd) PlaySfx(game.lastRoundWinner == pong::Hitter::Player ? Sfx::Sparkle : Sfx::Unrate);
        InvalidateRect(hwnd, nullptr, FALSE);
    }
};

std::unique_ptr<PongWin> s_pong;

LRESULT CALLBACK PongProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    PongWin* w = s_pong.get();
    switch (msg) {
        case WM_CREATE:
            if (w) {
                w->hwnd = h;
                w->EnsureFonts();
                ApplyWindowTheme(h, P());
                w->StartNewMatch();
                w->SetRunningTimer(true);
            }
            return 0;
        case WM_SIZE:
            if (w) {
                if (wp == SIZE_MINIMIZED) {
                    w->SetRunningTimer(false);
                } else {
                    w->UpdateButtonsLayout();
                    w->SetRunningTimer(true);
                    InvalidateRect(h, nullptr, FALSE);
                }
            }
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {S(460), S(540)};
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            if (w) w->Paint(dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wp == kPongTimer && w) w->Tick();
            return 0;
        case WM_MOUSEMOVE:
            if (w) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                const int hot = w->HitButton(pt);
                SetCursor(LoadCursorW(nullptr, hot ? IDC_HAND : IDC_ARROW));
                if (hot != w->hotBtn) {
                    w->hotBtn = hot;
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                    TrackMouseEvent(&tme);
                }
                const float dx = (float)pt.x - w->arenaCx;
                const float dy = (float)pt.y - w->arenaCy;
                if (!hot && w->arenaR > 10.0f && dx * dx + dy * dy <= (w->arenaR + (float)S(28)) * (w->arenaR + (float)S(28))) {
                    w->pointerActive = true;
                    w->pointerAngle = std::atan2(dy, dx);
                }
            }
            return 0;
        case WM_MOUSELEAVE:
            if (w) {
                w->hotBtn = 0;
                w->pointerActive = false;
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) return TRUE;
            break;
        case WM_LBUTTONDOWN:
            if (w) {
                SetFocus(h);
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                w->pressedBtn = w->HitButton(pt);
                if (w->pressedBtn) SetCapture(h);
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
            if (w) {
                const int pressed = std::exchange(w->pressedBtn, 0);
                if (GetCapture() == h) ReleaseCapture();
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (pressed && w->HitButton(pt) == pressed) w->OnButton(pressed);
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        case WM_KEYDOWN:
            if (w) {
                if (wp == VK_ESCAPE) {
                    DestroyWindow(h);
                    return 0;
                }
                if (wp == VK_LEFT || wp == 'A') {
                    w->keyLeft = true;
                    w->pointerActive = false;
                } else if (wp == VK_RIGHT || wp == 'D') {
                    w->keyRight = true;
                    w->pointerActive = false;
                } else if (wp == 'P' || (wp == VK_SPACE && w->game.phase != pong::Phase::MatchOver)) {
                    if (w->game.phase != pong::Phase::MatchOver) {
                        w->game.paused = !w->game.paused;
                        w->ResetClock();
                        InvalidateRect(h, nullptr, FALSE);
                    }
                } else if (wp == 'R' || ((wp == VK_SPACE || wp == VK_RETURN) && w->game.phase == pong::Phase::MatchOver)) {
                    w->StartNewMatch();
                }
            }
            return 0;
        case WM_KEYUP:
            if (w) {
                if (wp == VK_LEFT || wp == 'A') w->keyLeft = false;
                else if (wp == VK_RIGHT || wp == 'D') w->keyRight = false;
            }
            return 0;
        case WM_KILLFOCUS:
            if (w) {
                w->keyLeft = w->keyRight = false;
                w->pointerActive = false;
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            if (w) w->SetRunningTimer(false);
            return 0;
        case WM_NCDESTROY:
            // Free every byte of game state, GDI objects, and DIB pixels as soon as the window closes.
            s_pong.reset();
            GiveMemoryBackSoon();
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

void ShowCirclePong() {
    if (s_pong && s_pong->hwnd) {
        if (IsIconic(s_pong->hwnd)) ShowWindow(s_pong->hwnd, SW_RESTORE);
        SetForegroundWindow(s_pong->hwnd);
        return;
    }
    RegisterAppClass(kPongClass, PongProc);
    s_pong = std::make_unique<PongWin>();
    RECT r{0, 0, S(780), S(860)};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, g.dpi);
    int w = r.right - r.left, h = r.bottom - r.top;

    // Fit cleanly inside the monitor's work area on smaller or high-DPI screens.
    RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    MONITORINFO mi{sizeof(mi)};
    if (HMONITOR mon = MonitorFromWindow(g.hwnd ? g.hwnd : GetDesktopWindow(), MONITOR_DEFAULTTONEAREST);
        mon && GetMonitorInfoW(mon, &mi)) {
        work = mi.rcWork;
    }
    const int maxW = std::max(S(480), (int)((work.right - work.left) * 92 / 100));
    const int maxH = std::max(S(560), (int)((work.bottom - work.top) * 92 / 100));
    w = std::min(w, maxW);
    h = std::min(h, maxH);

    RECT owner{};
    if (g.hwnd) GetWindowRect(g.hwnd, &owner);
    int x = owner.left + (owner.right - owner.left - w) / 2;
    int y = owner.top + (owner.bottom - owner.top - h) / 2;
    x = std::clamp(x, (int)work.left, std::max((int)work.left, (int)work.right - w));
    y = std::clamp(y, (int)work.top, std::max((int)work.top, (int)work.bottom - h));

    HWND hwnd = CreateWindowExW(0, kPongClass, L"Circle Pong", WS_OVERLAPPEDWINDOW, x, y, w, h,
                                g.hwnd, nullptr, g.inst, nullptr);
    if (!hwnd) {
        s_pong.reset();
        return;
    }
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}

bool CirclePongOpen() { return s_pong && s_pong->hwnd && IsWindow(s_pong->hwnd); }

void CloseCirclePong() {
    if (CirclePongOpen()) DestroyWindow(s_pong->hwnd);
}

void CirclePongTheme() {
    if (!CirclePongOpen()) return;
    ApplyWindowTheme(s_pong->hwnd, P());
    s_pong->EnsureFonts();
    InvalidateRect(s_pong->hwnd, nullptr, FALSE);
}

void CirclePongSyncSettings() {
    if (!CirclePongOpen()) return;
    s_pong->game.collisionEnabled = g.pongCollision;
    InvalidateRect(s_pong->hwnd, nullptr, FALSE);
}

}  // namespace app
