// Circle Pong panel on Linux (View > Games and stats > Circle Pong...).
// Shares pong.h / pong.cpp with Windows. Allocates state only while open; closing frees everything
// and returns memory to the system so idle CPU/RAM/disk stay at zero.
#include "draw.h"
#include "panels_internal.h"
#include "pong.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace lx::panel {
namespace {

uint32_t OpponentColor(const Palette& p) {
    const int ar = (int)((p.accent >> 16) & 0xFF);
    const int ag = (int)((p.accent >> 8) & 0xFF);
    const int ab = (int)(p.accent & 0xFF);
    const bool accentIsRed = ar > ag + 45 && ar > ab + 45;
    if (accentIsRed) return p.dark ? 0x4ECDC4u : 0x0E7C7Bu;
    return p.dark ? 0xF2746Au : 0xCC4452u;
}

void FillDisc(float cx, float cy, float r, uint32_t rgb, float alpha = 1.0f, int segs = 40) {
    if (r <= 0.5f || alpha <= 0.002f) return;
    std::vector<SDL_FPoint> pts;
    pts.reserve((size_t)segs);
    for (int i = 0; i < segs; ++i) {
        const float a = pong::kTwoPi * (float)i / (float)segs;
        pts.push_back({cx + std::cos(a) * r, cy + std::sin(a) * r});
    }
    Polygon(pts, rgb, alpha);
}

void DrawArcBand(float cx, float cy, float ringR, float halfThick, float startA, float endA,
                 uint32_t rgb, float alpha = 1.0f, int segs = 20) {
    if (segs < 2 || alpha <= 0.002f) return;
    const float rIn = std::max(1.0f, ringR - halfThick);
    const float rOut = ringR + halfThick;
    std::vector<SDL_Vertex> v;
    v.reserve((size_t)(segs + 1) * 2);
    const SDL_FColor col = FColor(rgb, alpha);
    for (int i = 0; i <= segs; ++i) {
        const float t = (float)i / (float)segs;
        const float a = startA + (endA - startA) * t;
        const float ca = std::cos(a), sa = std::sin(a);
        v.push_back({{cx + ca * rIn, cy + sa * rIn}, col, {0, 0}});
        v.push_back({{cx + ca * rOut, cy + sa * rOut}, col, {0, 0}});
    }
    std::vector<int> idx;
    idx.reserve((size_t)segs * 6);
    for (int i = 0; i < segs; ++i) {
        const int b = i * 2;
        idx.insert(idx.end(), {b, b + 1, b + 3, b, b + 3, b + 2});
    }
    SDL_RenderGeometry(g.renderer, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

struct PongPanel {
    pong::Game game{};
    uint32_t matchCount = 0;
    uint64_t lastTicks = 0;
    bool keyLeft = false;
    bool keyRight = false;
    bool pointerActive = false;
    float pointerAngle = pong::kBottomAngle;

    Rect panel{};
    Rect btnNew{}, btnPause{}, btnPlayAgain{}, btnClose{};
    float arenaCx = 0, arenaCy = 0, arenaR = 0;

    void StartNewMatch() {
        ++matchCount;
        const uint32_t salt = (uint32_t)SDL_GetTicks() ^ (matchCount * 0x9E3779B1u) ^ g.rng();
        game.NewMatch(g.settings.pongCollision, salt);
        lastTicks = SDL_GetTicks();
    }

    void StepFrame() {
        game.collisionEnabled = g.settings.pongCollision;
        const uint64_t now = SDL_GetTicks();
        if (!lastTicks) lastTicks = now;
        const float dt = std::clamp((float)(now - lastTicks) * 0.001f, 0.0f, 0.05f);
        lastTicks = now;
        if (dt <= 0.0f) return;

        pong::Input in{};
        in.left = keyLeft;
        in.right = keyRight;
        in.hasPointer = pointerActive && !keyLeft && !keyRight;
        in.pointerAngle = pointerAngle;

        const pong::Events ev = game.Step(dt, in);
        if (ev.matchEnd) PlaySfx(game.playerScore > game.aiScore ? Sfx::Milestone : Sfx::Oops);
        else if (ev.roundEnd) PlaySfx(game.lastRoundWinner == pong::Hitter::Player ? Sfx::Sparkle : Sfx::Unrate);
    }
};

std::unique_ptr<PongPanel> s_pong;

void DrawPong(const Palette& p) {
    if (!s_pong) return;
    s_pong->StepFrame();

    Rect panel = DrawFrame(p, S(780), S(860), "Circle Pong");
    s_pong->panel = panel;

    const float pad = S(14);
    const float hudY = panel.y + S(42);
    const float hudH = S(42);
    const float botH = S(54);
    const uint32_t aiRgb = OpponentColor(p);

    // Close button in top-right corner of the dialog frame.
    const float closeSz = S(26);
    s_pong->btnClose = {panel.R() - pad - closeSz, panel.y + S(10), closeSz, closeSz};
    DrawButton(s_pong->btnClose, "X", p);

    // HUD band.
    Rect hud{panel.x + S(1), hudY, panel.w - S(2), hudH};
    Fill(hud, p.surface2);
    Fill({hud.x, hud.B() - 1, hud.w, 1}, p.border);

    FillDisc(hud.x + S(20), hud.y + hud.h * 0.5f, S(5), p.accent, 1.0f, 16);
    FillDisc(hud.R() - S(20), hud.y + hud.h * 0.5f, S(5), aiRgb, 1.0f, 16);

    char leftBuf[48], rightBuf[48], roundBuf[64], subBuf[64];
    std::snprintf(leftBuf, sizeof(leftBuf), "You  %d", s_pong->game.playerScore);
    std::snprintf(rightBuf, sizeof(rightBuf), "%d  AI", s_pong->game.aiScore);
    std::snprintf(roundBuf, sizeof(roundBuf), "Round %d / %d",
                  std::min(s_pong->game.round, pong::kTotalRounds), pong::kTotalRounds);
    std::snprintf(subBuf, sizeof(subBuf), "Rally %d  \xC2\xB7  Collision: %s",
                  s_pong->game.rally, s_pong->game.collisionEnabled ? "On" : "Off");

    DrawText(Font::Bold, leftBuf, hud.x + S(32), TextY(hud, Font::Bold), p.text, hud.w * 0.3f, 0);
    DrawText(Font::Bold, rightBuf, hud.x + hud.w * 0.7f, TextY(hud, Font::Bold), p.text, hud.w * 0.3f - S(32), 2);
    DrawText(Font::Bold, roundBuf, hud.x, hud.y + S(4), p.text, hud.w, 1);
    DrawText(Font::Small, subBuf, hud.x, hud.y + S(24), p.sub, hud.w, 1);

    // Big circular arena.
    const float arenaTop = hud.B() + S(4);
    const float availH = std::max(S(140), panel.B() - botH - arenaTop);
    const float availW = std::max(S(140), panel.w - S(16));
    const float R = std::min(availW, availH) * 0.482f;
    const float cx = panel.x + panel.w * 0.5f;
    const float cy = arenaTop + availH * 0.5f;
    s_pong->arenaCx = cx;
    s_pong->arenaCy = cy;
    s_pong->arenaR = R;

    const uint32_t arenaFill = p.dark ? Mix(p.surface, p.bg, 35) : p.surface;
    FillDisc(cx, cy, R, arenaFill, 1.0f, 80);
    DrawArcBand(cx, cy, R * 0.50f, std::max(0.5f, S(1) * 0.5f), 0.0f, pong::kTwoPi, p.border, 0.55f, 56);
    FillDisc(cx, cy, std::max(2.0f, S(3)), p.border, 0.75f, 16);
    DrawArcBand(cx, cy, R, std::max(1.0f, S(2) * 0.75f), 0.0f, pong::kTwoPi, Mix(p.border, p.sub, 45), 0.92f, 80);

    // Curved paddles along the rim with rounded endcaps.
    const pong::Game& gm = s_pong->game;
    const float ringR = R * pong::kPaddleRadius;
    const float halfThick = std::max(3.5f, R * pong::kPaddleThickness * 0.5f);
    const uint32_t pCol = Mix(p.accent, 0xFFFFFFu, (int)(gm.player.hitFlash * 45.0f));
    const uint32_t aCol = Mix(aiRgb, 0xFFFFFFu, (int)(gm.ai.hitFlash * 45.0f));
    const bool overlapping = !gm.collisionEnabled &&
                             std::fabs(pong::AngleDiff(gm.player.angle, gm.ai.angle)) < pong::kPaddleHalfArc * 2.0f;

    auto drawPaddle = [&](float rr, float ht, float ang, uint32_t col, float alpha) {
        const float capInset = ht / std::max(1.0f, rr);
        const float span = std::max(0.01f, pong::kPaddleHalfArc - capInset);
        DrawArcBand(cx, cy, rr, ht, ang - span, ang + span, col, alpha, 20);
        FillDisc(cx + std::cos(ang - span) * rr, cy + std::sin(ang - span) * rr, ht, col, alpha, 12);
        FillDisc(cx + std::cos(ang + span) * rr, cy + std::sin(ang + span) * rr, ht, col, alpha, 12);
    };
    drawPaddle(ringR, halfThick, gm.ai.angle, aCol, overlapping ? 0.82f : 1.0f);
    drawPaddle(overlapping ? ringR - halfThick * 0.25f : ringR,
               overlapping ? halfThick * 0.85f : halfThick, gm.player.angle, pCol, 0.96f);

    if (s_pong->pointerActive && !s_pong->keyLeft && !s_pong->keyRight) {
        const float ca = std::cos(s_pong->pointerAngle), sa = std::sin(s_pong->pointerAngle);
        ThickLine(cx + ca * (R + S(2)), cy + sa * (R + S(2)),
                  cx + ca * (R + S(7)), cy + sa * (R + S(7)), S(2), p.accent);
    }

    if (gm.rimPulse > 0.01f) {
        const float hx = cx + std::cos(gm.rimPulseAngle) * ringR;
        const float hy = cy + std::sin(gm.rimPulseAngle) * ringR;
        const uint32_t pulseCol = gm.rimPulseWho == pong::Hitter::Player ? p.accent : aiRgb;
        DrawArcBand(hx, hy, halfThick * (1.1f + (1.0f - gm.rimPulse) * 2.4f), S(1.2f),
                    0.0f, pong::kTwoPi, pulseCol, gm.rimPulse * 0.55f, 20);
    }

    if (gm.bumpFlash > 0.01f) {
        const float bx = cx + std::cos(gm.bumpAngle) * ringR;
        const float by = cy + std::sin(gm.bumpAngle) * ringR;
        FillDisc(bx, by, halfThick * (1.2f + gm.bumpFlash * 0.9f), 0xFFFFFFu, gm.bumpFlash * 0.65f, 16);
    }

    // Serve telegraph or ball + fading motion trail.
    const float ballR = std::max(4.0f, R * pong::kBallRadius);
    const uint32_t ballTint = gm.lastHitter == pong::Hitter::Player ? Mix(p.text, p.accent, 55)
                              : gm.lastHitter == pong::Hitter::Ai   ? Mix(p.text, aiRgb, 55)
                                                                    : p.text;
    if (gm.phase == pong::Phase::Serving) {
        const float dx = std::cos(gm.serveAngle), dy = std::sin(gm.serveAngle);
        const float tipX = cx + dx * R * 0.28f, tipY = cy + dy * R * 0.28f;
        const uint32_t arrowCol = gm.lastHitter == pong::Hitter::Ai ? p.accent : aiRgb;
        ThickLine(cx, cy, tipX, tipY, S(2.5f), arrowCol);
        const float head = S(7);
        ThickLine(tipX, tipY, tipX - (dx * 0.8f - dy * 0.6f) * head, tipY - (dy * 0.8f + dx * 0.6f) * head, S(2.5f), arrowCol);
        ThickLine(tipX, tipY, tipX - (dx * 0.8f + dy * 0.6f) * head, tipY - (dy * 0.8f - dx * 0.6f) * head, S(2.5f), arrowCol);
        FillDisc(cx, cy, ballR, p.text, 0.95f, 20);
    } else if (gm.phase == pong::Phase::Playing) {
        for (int i = gm.trailCount - 1; i >= 0; --i) {
            const float frac = 1.0f - (float)(i + 1) / (float)(pong::kTrailLen + 1);
            FillDisc(cx + gm.trailX[i] * R, cy + gm.trailY[i] * R,
                     ballR * (0.45f + 0.45f * frac), ballTint, frac * 0.34f, 14);
        }
        const float bx = cx + gm.ballX * R, by = cy + gm.ballY * R;
        FillDisc(bx, by, ballR, ballTint, 1.0f, 20);
        FillDisc(bx - ballR * 0.22f, by - ballR * 0.22f, ballR * 0.35f, 0xFFFFFFu, 0.55f, 12);
    }

    // Center card on MatchOver / Paused / RoundOver.
    s_pong->btnPlayAgain = {};
    if (gm.phase == pong::Phase::MatchOver || gm.paused || gm.phase == pong::Phase::RoundOver) {
        const float cw = S(240), ch = gm.phase == pong::Phase::MatchOver ? S(136) : S(64);
        Rect card{std::round(cx - cw * 0.5f), std::round(cy - ch * 0.5f), cw, ch};
        Fill(card, p.surface2);
        Frame(card, p.border);
        if (gm.phase == pong::Phase::MatchOver) {
            const bool won = gm.playerScore > gm.aiScore;
            char head[64], detail[64];
            std::snprintf(head, sizeof(head), "%s %d\xE2\x80\x93%d",
                          won ? "You win" : "AI wins", gm.playerScore, gm.aiScore);
            std::snprintf(detail, sizeof(detail), "5 rounds  \xC2\xB7  Best rally %d", gm.bestRally);
            DrawText(Font::Title, head, card.x, card.y + S(14), won ? p.accent : aiRgb, card.w, 1);
            DrawText(Font::Small, detail, card.x, card.y + S(48), p.sub, card.w, 1);
            s_pong->btnPlayAgain = {std::round(cx - S(58)), card.y + S(84), S(116), S(32)};
            DrawButton(s_pong->btnPlayAgain, "Play again", p, true);
        } else if (gm.paused) {
            DrawText(Font::Bold, "Paused", card.x, card.y + S(12), p.text, card.w, 1);
            DrawText(Font::Small, "Press Space or P to resume", card.x, card.y + S(36), p.sub, card.w, 1);
        } else {
            char msg[64];
            std::snprintf(msg, sizeof(msg), "%s took round %d",
                          gm.lastRoundWinner == pong::Hitter::Player ? "You" : "AI", gm.roundsPlayed);
            DrawText(Font::Bold, msg, card.x, card.y + S(12),
                     gm.lastRoundWinner == pong::Hitter::Player ? p.accent : aiRgb, card.w, 1);
            DrawText(Font::Small, "Next round...", card.x, card.y + S(36), p.sub, card.w, 1);
        }
    }

    // Bottom buttons & hint.
    const float bw = S(96), bh = S(28), gap = S(8);
    const float by = panel.B() - botH + S(6);
    const float bx = std::round(panel.x + (panel.w - (bw * 2 + gap)) * 0.5f);
    s_pong->btnNew = {bx, by, bw, bh};
    s_pong->btnPause = {bx + bw + gap, by, bw, bh};
    DrawButton(s_pong->btnNew, "New match", p);
    DrawButton(s_pong->btnPause, gm.paused ? "Resume" : "Pause", p, false, gm.phase != pong::Phase::MatchOver);
    DrawText(Font::Small, "A / D, Left / Right, or mouse  \xC2\xB7  Paddle collision in Preferences",
             panel.x + S(12), panel.B() - S(22), p.sub, panel.w - S(24), 1);
}

void PongMouseDown(float x, float y, int) {
    if (!s_pong) return;
    if (!s_pong->panel.In(x, y) || s_pong->btnClose.In(x, y)) {
        ClosePanel();
        return;
    }
    if (s_pong->btnNew.In(x, y) || (s_pong->btnPlayAgain.w > 0 && s_pong->btnPlayAgain.In(x, y))) {
        s_pong->StartNewMatch();
    } else if (s_pong->btnPause.In(x, y) && s_pong->game.phase != pong::Phase::MatchOver) {
        s_pong->game.paused = !s_pong->game.paused;
        s_pong->lastTicks = SDL_GetTicks();
    }
    g.redraw = true;
}

void PongMouseMove(float x, float y) {
    if (!s_pong || s_pong->arenaR <= 10.0f) return;
    const float dx = x - s_pong->arenaCx;
    const float dy = y - s_pong->arenaCy;
    const float lim = s_pong->arenaR + S(28);
    if (dx * dx + dy * dy <= lim * lim && !s_pong->btnNew.In(x, y) && !s_pong->btnPause.In(x, y) &&
        !s_pong->btnClose.In(x, y) && !s_pong->btnPlayAgain.In(x, y)) {
        s_pong->pointerActive = true;
        s_pong->pointerAngle = std::atan2(dy, dx);
    }
}

void PongKeyDown(const SDL_KeyboardEvent& e) {
    if (!s_pong) return;
    if (e.key == SDLK_ESCAPE) {
        ClosePanel();
        return;
    }
    if (e.key == SDLK_LEFT || e.key == SDLK_A) {
        s_pong->keyLeft = true;
        s_pong->pointerActive = false;
    } else if (e.key == SDLK_RIGHT || e.key == SDLK_D) {
        s_pong->keyRight = true;
        s_pong->pointerActive = false;
    } else if (e.key == SDLK_P || (e.key == SDLK_SPACE && s_pong->game.phase != pong::Phase::MatchOver)) {
        if (s_pong->game.phase != pong::Phase::MatchOver) {
            s_pong->game.paused = !s_pong->game.paused;
            s_pong->lastTicks = SDL_GetTicks();
        }
    } else if (e.key == SDLK_R || ((e.key == SDLK_SPACE || e.key == SDLK_RETURN) && s_pong->game.phase == pong::Phase::MatchOver)) {
        s_pong->StartNewMatch();
    }
    g.redraw = true;
}

void PongKeyUp(const SDL_KeyboardEvent& e) {
    if (!s_pong) return;
    if (e.key == SDLK_LEFT || e.key == SDLK_A) s_pong->keyLeft = false;
    else if (e.key == SDLK_RIGHT || e.key == SDLK_D) s_pong->keyRight = false;
}

void PongClose() {
    s_pong.reset();
    GiveMemoryBackSoon();
}

}  // namespace

const Ops kPongOps{
    .draw = DrawPong,
    .mouseDown = PongMouseDown,
    .mouseMove = PongMouseMove,
    .key = PongKeyDown,
    .keyUp = PongKeyUp,
    .close = PongClose,
};

}  // namespace lx::panel

namespace lx {

void OpenPong() {
    if (panel::g_kind != panel::Kind::Pong) {
        ClosePanel();
        panel::s_pong = std::make_unique<panel::PongPanel>();
        panel::s_pong->StartNewMatch();
        panel::g_kind = panel::Kind::Pong;
    }
    g.redraw = true;
}

bool PongOpen() { return panel::g_kind == panel::Kind::Pong && panel::s_pong != nullptr; }

bool PongAnimating() { return PongOpen() && !panel::s_pong->game.paused; }

}  // namespace lx
