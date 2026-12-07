// Circle Pong: portable 360-degree circular ping pong physics, collision pushing, and Fun-driven AI.
#include "pong.h"
#include "mystery_door.h"

#include <algorithm>
#include <cmath>

namespace pong {

namespace {

constexpr float kPlayerBaseSpeed = 5.15f;    // rad/s smooth cruising speed
constexpr float kPlayerCatchupSpeed = 7.05f; // rad/s max catch-up surge across large gaps
constexpr float kPlayerDriveResp = 30.0f;    // exponential smoothing rate when steering (1/s)
constexpr float kPlayerBrakeResp = 22.0f;    // exponential smoothing rate when coasting to rest
constexpr float kServeSpeed = 0.96f;         // arena radii / s
constexpr float kMaxBallSpeed = 2.22f;       // arena radii / s
constexpr float kServeDelay = 0.70f;         // seconds before serve launches
constexpr float kRoundPause = 1.05f;         // seconds between rounds
constexpr float kMinInwardCos = 0.40f;       // >= ~23.5 deg inward from tangent (prevents rim-skimming)
constexpr int kSubsteps = 4;

uint32_t NextRng(uint32_t& state) {
    state += 0x9E3779B9u;
    uint32_t x = state;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    return x ^ (x >> 16);
}

float RngUnit(uint32_t& state) {
    return (float)(NextRng(state) >> 8) * (1.0f / 16777216.0f);
}

// Computes the reflected velocity when the ball at rim angle `hitAngle` hits a paddle at
// normalized offset `normOffset` in [-1, 1] moving with angular velocity `paddleOmega`.
void ComputeReflection(float hitAngle, float vx, float vy, float normOffset, float paddleOmega,
                       float speedBoost, float& outVx, float& outVy) {
    const float nx = std::cos(hitAngle);
    const float ny = std::sin(hitAngle);
    const float tx = -ny;
    const float ty = nx;

    // Standard specular reflection across outward normal N.
    const float vDotN = vx * nx + vy * ny;
    float rvx = vx - 2.0f * vDotN * nx;
    float rvy = vy - 2.0f * vDotN * ny;

    const float speed = std::min(kMaxBallSpeed, std::hypot(vx, vy) * speedBoost + 0.015f);
    // Rotate reflected direction by paddle contact offset + slice from paddle movement.
    const float baseAngle = std::atan2(rvy, rvx);
    const float steer = std::clamp(normOffset, -1.0f, 1.0f) * 0.58f + std::clamp(paddleOmega, -4.5f, 4.5f) * 0.065f;
    float dirX = std::cos(baseAngle + steer);
    float dirY = std::sin(baseAngle + steer);

    // Enforce a minimum inward radial component so the ball always crosses the arena cleanly.
    const float inward = -(dirX * nx + dirY * ny);
    if (inward < kMinInwardCos) {
        const float tang = dirX * tx + dirY * ty;
        const float tangSign = tang >= 0.0f ? 1.0f : -1.0f;
        const float tangMag = std::sqrt(std::max(0.0f, 1.0f - kMinInwardCos * kMinInwardCos));
        dirX = -kMinInwardCos * nx + tangSign * tangMag * tx;
        dirY = -kMinInwardCos * ny + tangSign * tangMag * ty;
    }
    const float len = std::max(1e-5f, std::hypot(dirX, dirY));
    outVx = (dirX / len) * speed;
    outVy = (dirY / len) * speed;
}

AiProfile BuildAiProfile(uint32_t matchSalt) {
    const float diff = mystery::FunDifficulty(matchSalt);
    const float style = mystery::FunUnit(0x41495052u ^ matchSalt);
    const float reactionJitter = (mystery::FunUnit(0x52454143u ^ matchSalt) - 0.5f) * 0.014f;

    AiProfile p{};
    p.difficulty = diff;
    p.maxSpeed = 3.85f + 1.25f * diff;
    p.accel = 17.0f + 11.0f * diff;  // exponential smoothing responsiveness (1/s)
    p.reactionDelay = std::clamp(0.080f - 0.062f * diff + reactionJitter, 0.016f, 0.092f);
    p.aimSkill = 0.65f + 0.33f * diff;
    p.noiseAmp = 0.042f - 0.035f * diff;
    p.pushAggression = std::clamp(0.45f + 0.45f * diff + (style - 0.5f) * 0.24f, 0.25f, 0.98f);
    p.anticipation = 0.58f + 0.39f * diff;
    return p;
}

float SmoothStep01(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Computes desired player angular velocity with smooth catch-up acceleration across wide arcs
// while keeping small adjustments crisp and preserving the challenge.
float ComputePlayerDrive(Game& g, const Input& in, float dt, float& outMaxSpeed) {
    outMaxSpeed = kPlayerCatchupSpeed;
    if (in.left != in.right) {
        // From the bottom edge (+pi/2, screen Y-down): Right moves CCW (-angle), Left moves CW (+angle).
        const int dir = in.right ? -1 : 1;
        if (dir == g.playerHoldDir) g.playerHoldTime = std::min(1.0f, g.playerHoldTime + dt);
        else {
            g.playerHoldDir = dir;
            g.playerHoldTime = 0.0f;
        }
        // Smooth S-curve sprint ramp over 0.22s of sustained hold.
        const float holdBoost = SmoothStep01(g.playerHoldTime / 0.22f) * 1.40f;

        // Extra catch-up surge when actively chasing a far incoming shot in the right direction.
        float chaseBoost = 0.0f;
        if (g.phase == Phase::Playing && g.lastHitter == Hitter::Ai) {
            const float hitR = kPaddleRadius - kPaddleThickness * 0.5f - kBallRadius;
            float hitAngle = 0.0f, tHit = 0.0f;
            if (PredictRimHit(g.ballX, g.ballY, g.ballVx, g.ballVy, hitR, hitAngle, tHit)) {
                const float toHit = AngleDiff(g.player.angle, hitAngle);
                if (toHit * (float)dir > 0.45f) {
                    chaseBoost = SmoothStep01((std::fabs(toHit) - 0.45f) / 1.45f) * 1.35f;
                }
            }
        }
        const float speed = std::min(kPlayerCatchupSpeed, kPlayerBaseSpeed + holdBoost + chaseBoost);
        outMaxSpeed = speed;
        return (float)dir * speed;
    }

    g.playerHoldDir = 0;
    g.playerHoldTime = std::max(0.0f, g.playerHoldTime - dt * 5.0f);

    if (in.hasPointer) {
        const float diff = AngleDiff(g.player.angle, in.pointerAngle);
        const float dist = std::fabs(diff);
        if (dist < 0.004f) return 0.0f;
        // Scale catch-up speed smoothly with angular gap so far sweeps glide fast and close aim
        // settles cleanly without overshoot.
        const float gapBoost = SmoothStep01((dist - 0.28f) / 1.55f) * (kPlayerCatchupSpeed - kPlayerBaseSpeed);
        const float maxSpd = kPlayerBaseSpeed + gapBoost;
        outMaxSpeed = maxSpd;
        return std::clamp(diff * 21.0f, -maxSpd, maxSpd);
    }
    return 0.0f;
}

// Decides the AI's desired angular velocity using exact ray-circle interception, one-bounce
// counter-attack shot selection, and collision-aware pathing/blocking.
float ComputeAiDrive(Game& g, float dt) {
    const AiProfile& prof = g.aiProfile;
    if (g.phase == Phase::Serving) {
        // During serve telegraph, prepare for serves heading toward the top/AI or pre-position.
        float goal = kTopAngle;
        if (g.lastHitter == Hitter::Player) {
            goal = g.serveAngle;
        } else {
            goal = WrapAngle(g.serveAngle + kPi);
        }
        const float d = AngleDiff(g.ai.angle, goal);
        return std::clamp(d * 10.0f, -prof.maxSpeed, prof.maxSpeed);
    }
    if (g.phase != Phase::Playing) return 0.0f;

    g.aiReactTimer -= dt;
    if (g.aiReactTimer <= 0.0f) {
        g.aiReactTimer = prof.reactionDelay;
        g.aiCachedNoise = (RngUnit(g.roundRng) * 2.0f - 1.0f) * prof.noiseAmp;

        const float hitR = kPaddleRadius - kPaddleThickness * 0.5f - kBallRadius;
        float hitAngle = 0.0f, tHit = 0.0f;
        const bool hasHit = PredictRimHit(g.ballX, g.ballY, g.ballVx, g.ballVy, hitR, hitAngle, tHit);

        if (hasHit && g.lastHitter != Hitter::Ai) {
            // Defend and counter-attack: simulate 5 paddle offsets one bounce ahead and choose the
            // return that sends the ball farthest from where the player is heading.
            const float hx = std::cos(hitAngle) * hitR;
            const float hy = std::sin(hitAngle) * hitR;
            const float playerPred = WrapAngle(g.player.angle + g.player.omega * std::clamp(tHit, 0.0f, 0.35f));
            const float distToHit = std::fabs(AngleDiff(g.ai.angle, hitAngle));
            const float minReachTime = distToHit / std::max(0.5f, prof.maxSpeed);
            const bool urgent = tHit < minReachTime + 0.14f;

            static constexpr float kOffsets[] = {-0.72f, -0.36f, 0.0f, 0.36f, 0.72f};
            float bestOff = 0.0f;
            float bestScore = -1e9f;
            for (float off : kOffsets) {
                if (urgent && std::fabs(off) > 0.38f) continue;
                float rvx = 0.0f, rvy = 0.0f;
                ComputeReflection(hitAngle, g.ballVx, g.ballVy, off, 0.0f, 1.045f, rvx, rvy);
                float nextAngle = 0.0f, nextTime = 0.0f;
                if (!PredictRimHit(hx, hy, rvx, rvy, hitR, nextAngle, nextTime)) continue;

                // Score by angular separation from player's predicted spot, plus bonus for sending
                // the ball against the player's current movement direction.
                const float sep = std::fabs(AngleDiff(playerPred, nextAngle));
                const float awayFromMotion = (AngleDiff(playerPred, nextAngle) * g.player.omega < 0.0f) ? 0.22f : 0.0f;
                const float safetyPenalty = urgent ? std::fabs(off) * 0.9f : std::fabs(off) * 0.08f;
                const float score = sep + awayFromMotion - safetyPenalty;
                if (score > bestScore) {
                    bestScore = score;
                    bestOff = off;
                }
            }
            const float aimOff = bestOff * kPaddleHalfArc * prof.aimSkill;
            g.aiTargetAngle = WrapAngle(hitAngle - aimOff + g.aiCachedNoise);
        } else if (hasHit) {
            // Ball is heading toward the player after an AI hit.
            // If collision is enabled and AI is nearby, try a smart body-block on the player's
            // approach side (outside the ball's exit lane so AI doesn't save its own shot!).
            bool bodyBlock = false;
            if (g.collisionEnabled && prof.pushAggression > 0.45f && tHit > 0.22f && tHit < 1.35f) {
                const float pDelta = AngleDiff(hitAngle, g.player.angle);
                const float side = pDelta >= 0.0f ? 1.0f : -1.0f;
                const float blockPos = WrapAngle(hitAngle + side * (kPaddleHalfArc * 2.25f));
                const float aiDistToBlock = std::fabs(AngleDiff(g.ai.angle, blockPos));
                const float pDistToHit = std::fabs(pDelta);
                // Only block if player isn't already covering the hit and AI can get in the way.
                if (pDistToHit > kPaddleHalfArc * 0.9f && aiDistToBlock < 1.35f * prof.pushAggression) {
                    g.aiTargetAngle = blockPos;
                    bodyBlock = true;
                }
            }
            if (!bodyBlock) {
                // Proactive guard position across the circle from where the player will strike.
                const float antipode = WrapAngle(hitAngle + kPi);
                const float blend = prof.anticipation;
                const float guard = WrapAngle(g.ai.angle + AngleDiff(g.ai.angle, antipode) * blend);
                g.aiTargetAngle = WrapAngle(guard + g.aiCachedNoise * 0.5f);
            }
        }
    }

    float diff = AngleDiff(g.ai.angle, g.aiTargetAngle);
    if (std::fabs(diff) < 0.008f) return 0.0f;

    // Collision-aware pathing: if the player sits in the middle of the shortest arc, compare
    // going the long way around vs pushing through.
    if (g.collisionEnabled) {
        const float toPlayer = AngleDiff(g.ai.angle, g.player.angle);
        const bool sameDir = (diff > 0.0f && toPlayer > 0.0f) || (diff < 0.0f && toPlayer < 0.0f);
        const bool playerInWay = sameDir && std::fabs(toPlayer) < std::fabs(diff) + kPaddleHalfArc * 0.5f &&
                                 std::fabs(toPlayer) > kPaddleHalfArc * 1.1f;
        if (playerInWay) {
            const float longDiff = diff > 0.0f ? diff - kTwoPi : diff + kTwoPi;
            const float pushPenalty = 1.65f - 0.45f * prof.pushAggression;
            if (std::fabs(longDiff) < std::fabs(diff) * pushPenalty + 0.35f) diff = longDiff;
        }
    }

    return std::clamp(diff * 12.5f, -prof.maxSpeed, prof.maxSpeed);
}

void StepPaddleSmooth(Paddle& p, float desired, float responsiveness, float maxSpeed, float dt) {
    const float blend = 1.0f - std::exp(-responsiveness * dt);
    p.omega = std::clamp(p.omega + (desired - p.omega) * blend, -maxSpeed, maxSpeed);
    p.angle = WrapAngle(p.angle + p.omega * dt);
}

bool ResolvePaddleCollision(Game& g, float playerDrive, float aiDrive) {
    if (!g.collisionEnabled) return false;
    const float minSep = kPaddleHalfArc * 2.0f;
    const float d = AngleDiff(g.player.angle, g.ai.angle);
    const float absD = std::fabs(d);
    if (absD >= minSep) return false;

    const float dir = absD > 1e-4f ? (d > 0.0f ? 1.0f : -1.0f)
                                   : (g.player.omega >= g.ai.omega ? 1.0f : -1.0f);
    const float pen = minSep - absD;

    // Positive push means that paddle is actively driving into the other along the rim.
    const float pPush = playerDrive * dir;
    const float aPush = -aiDrive * dir;

    if (pPush > 0.15f && aPush <= 0.15f) {
        // Player shoves opponent along the rim.
        g.ai.angle = WrapAngle(g.ai.angle + dir * pen * 0.88f);
        g.player.angle = WrapAngle(g.player.angle - dir * pen * 0.12f);
        g.ai.omega = dir * std::max(std::fabs(g.ai.omega), std::fabs(g.player.omega) * 0.92f + 0.55f);
        g.player.omega *= 0.85f;
    } else if (aPush > 0.15f && pPush <= 0.15f) {
        // Opponent shoves player along the rim.
        g.player.angle = WrapAngle(g.player.angle - dir * pen * 0.88f);
        g.ai.angle = WrapAngle(g.ai.angle + dir * pen * 0.12f);
        g.player.omega = -dir * std::max(std::fabs(g.player.omega), std::fabs(g.ai.omega) * 0.92f + 0.55f);
        g.ai.omega *= 0.85f;
    } else if (pPush > 0.15f && aPush > 0.15f) {
        // Head-on contest: stronger pusher gradually gains ground.
        const float total = pPush + aPush;
        const float pShare = aPush / total;
        const float aShare = pPush / total;
        g.player.angle = WrapAngle(g.player.angle - dir * pen * pShare);
        g.ai.angle = WrapAngle(g.ai.angle + dir * pen * aShare);
        const float net = (pPush - aPush) * 0.45f;
        g.player.omega = dir * net;
        g.ai.omega = dir * net;
    } else {
        // Gentle contact with neither actively shoving.
        g.player.angle = WrapAngle(g.player.angle - dir * pen * 0.5f);
        g.ai.angle = WrapAngle(g.ai.angle + dir * pen * 0.5f);
        const float avg = (g.player.omega + g.ai.omega) * 0.5f;
        g.player.omega = avg;
        g.ai.omega = avg;
    }

    // Strict separation guarantee so paddles never clip even under extreme speeds.
    const float d2 = AngleDiff(g.player.angle, g.ai.angle);
    if (std::fabs(d2) < minSep) {
        const float fix = (minSep - std::fabs(d2)) * 0.5f + 1e-4f;
        const float dir2 = std::fabs(d2) > 1e-4f ? (d2 > 0.0f ? 1.0f : -1.0f) : dir;
        g.player.angle = WrapAngle(g.player.angle - dir2 * fix);
        g.ai.angle = WrapAngle(g.ai.angle + dir2 * fix);
    }

    g.bumpFlash = 1.0f;
    g.bumpAngle = WrapAngle(g.player.angle + dir * kPaddleHalfArc);
    return true;
}

}  // namespace

float WrapAngle(float a) {
    a -= kTwoPi * std::floor((a + kPi) / kTwoPi);
    if (a <= -kPi) a += kTwoPi;
    else if (a > kPi) a -= kTwoPi;
    return a;
}

float AngleDiff(float from, float to) { return WrapAngle(to - from); }

bool PredictRimHit(float bx, float by, float vx, float vy, float targetR, float& outAngle, float& outTime) {
    const float a = vx * vx + vy * vy;
    if (a < 1e-6f) return false;
    const float b = 2.0f * (bx * vx + by * vy);
    const float c = bx * bx + by * by - targetR * targetR;
    const float disc = b * b - 4.0f * a * c;
    if (disc < 0.0f) return false;
    const float sq = std::sqrt(disc);
    float t = (-b + sq) / (2.0f * a);
    if (t <= 0.0f) return false;
    const float hx = bx + t * vx;
    const float hy = by + t * vy;
    outAngle = std::atan2(hy, hx);
    outTime = t;
    return true;
}

void Game::NewMatch(bool collision, uint32_t salt) {
    collisionEnabled = collision;
    paused = false;
    matchSalt = salt ? salt : 1u;
    roundRng = mystery::FunMix(0x43504F4Eu ^ matchSalt);
    aiProfile = BuildAiProfile(matchSalt);
    playerScore = 0;
    aiScore = 0;
    roundsPlayed = 0;
    bestRally = 0;
    lastRoundWinner = Hitter::None;
    StartRound(1);
}

void Game::StartRound(int roundIndex) {
    round = roundIndex;
    phase = Phase::Serving;
    phaseTimer = kServeDelay;
    rally = 0;

    player = {kBottomAngle, 0.0f, 0.0f};
    ai = {kTopAngle, 0.0f, 0.0f};
    ballX = 0.0f;
    ballY = 0.0f;
    ballVx = 0.0f;
    ballVy = 0.0f;
    bumpFlash = 0.0f;
    rimPulse = 0.0f;
    rimPulseWho = Hitter::None;
    playerHoldTime = 0.0f;
    playerHoldDir = 0;
    trailCount = 0;
    trailAccum = 0.0f;
    aiReactTimer = 0.0f;

    // Alternate who receives the serve each round, with a readable random spread around bottom/top.
    const bool toPlayer = (roundIndex & 1) == 1;
    const float spread = (RngUnit(roundRng) * 2.0f - 1.0f) * 0.55f;
    serveAngle = WrapAngle((toPlayer ? kBottomAngle : kTopAngle) + spread);
    // Server gets credit if the receiver misses the serve untouched.
    lastHitter = toPlayer ? Hitter::Ai : Hitter::Player;
    aiTargetAngle = kTopAngle;
}

Events Game::Step(float dt, const Input& in) {
    Events ev{};
    if (paused || dt <= 0.0f) return ev;
    dt = std::min(dt, 0.05f);

    player.hitFlash = std::max(0.0f, player.hitFlash - dt * 3.8f);
    ai.hitFlash = std::max(0.0f, ai.hitFlash - dt * 3.8f);
    bumpFlash = std::max(0.0f, bumpFlash - dt * 4.5f);
    rimPulse = std::max(0.0f, rimPulse - dt * 3.2f);

    if (phase == Phase::MatchOver) return ev;

    if (phase == Phase::RoundOver) {
        phaseTimer -= dt;
        if (phaseTimer <= 0.0f) StartRound(roundsPlayed + 1);
        return ev;
    }

    if (phase == Phase::Serving) {
        // Let both paddles glide into position while the serve arrow charges.
        float pMax = kPlayerBaseSpeed;
        const float pDrive = ComputePlayerDrive(*this, in, dt, pMax);
        const float aDrive = ComputeAiDrive(*this, dt);
        const float pResp = std::fabs(pDrive) > 0.05f ? kPlayerDriveResp : kPlayerBrakeResp;
        StepPaddleSmooth(player, pDrive, pResp, pMax, dt);
        StepPaddleSmooth(ai, aDrive, aiProfile.accel, aiProfile.maxSpeed, dt);
        if (ResolvePaddleCollision(*this, pDrive, aDrive)) ev.paddleBump = true;

        phaseTimer -= dt;
        if (phaseTimer <= 0.0f) {
            phase = Phase::Playing;
            ballVx = std::cos(serveAngle) * kServeSpeed;
            ballVy = std::sin(serveAngle) * kServeSpeed;
            aiReactTimer = 0.0f;
        }
        return ev;
    }

    // Playing: substep movement and collisions so fast balls never tunnel through paddles.
    const float subDt = dt / (float)kSubsteps;
    bool bumpedThisFrame = false;

    for (int s = 0; s < kSubsteps && phase == Phase::Playing; ++s) {
        float pMax = kPlayerBaseSpeed;
        const float pDrive = ComputePlayerDrive(*this, in, subDt, pMax);
        const float aDrive = ComputeAiDrive(*this, subDt);

        const float pResp = std::fabs(pDrive) > 0.05f ? kPlayerDriveResp : kPlayerBrakeResp;
        StepPaddleSmooth(player, pDrive, pResp, pMax, subDt);
        StepPaddleSmooth(ai, aDrive, aiProfile.accel, aiProfile.maxSpeed, subDt);
        if (ResolvePaddleCollision(*this, pDrive, aDrive) && !bumpedThisFrame) {
            bumpedThisFrame = true;
            ev.paddleBump = true;
        }

        ballX += ballVx * subDt;
        ballY += ballVy * subDt;

        const float r = std::hypot(ballX, ballY);
        const float innerHitR = kPaddleRadius - kPaddleThickness * 0.5f - kBallRadius;
        const float outerHitR = kPaddleRadius + kPaddleThickness * 0.75f + kBallRadius;
        const float vRad = r > 1e-5f ? (ballX * ballVx + ballY * ballVy) / r : 0.0f;

        if (vRad > 0.0f && r >= innerHitR && r <= outerHitR) {
            const float ballAngle = std::atan2(ballY, ballX);
            const float hitArc = kPaddleHalfArc + std::atan2(kBallRadius * 0.92f, kPaddleRadius);
            const float pDiff = AngleDiff(player.angle, ballAngle);
            const float aDiff = AngleDiff(ai.angle, ballAngle);
            const bool pHit = std::fabs(pDiff) <= hitArc;
            const bool aHit = std::fabs(aDiff) <= hitArc;

            if (pHit || aHit) {
                // If collision is off and both paddles overlap at the ball, prefer the defender
                // (not lastHitter), or the paddle whose center is closer.
                bool usePlayer = pHit;
                if (pHit && aHit) {
                    if (lastHitter == Hitter::Ai) usePlayer = true;
                    else if (lastHitter == Hitter::Player) usePlayer = false;
                    else usePlayer = std::fabs(pDiff) <= std::fabs(aDiff);
                }

                Paddle& pad = usePlayer ? player : ai;
                const float normOff = std::clamp((usePlayer ? pDiff : aDiff) / kPaddleHalfArc, -1.0f, 1.0f);
                ComputeReflection(ballAngle, ballVx, ballVy, normOff, pad.omega, 1.045f, ballVx, ballVy);

                // Place ball cleanly inside the paddle ring so it cannot double-trigger.
                const float safeR = innerHitR - 0.002f;
                ballX = std::cos(ballAngle) * safeR;
                ballY = std::sin(ballAngle) * safeR;

                pad.hitFlash = 1.0f;
                rimPulse = 1.0f;
                rimPulseAngle = ballAngle;
                rimPulseWho = usePlayer ? Hitter::Player : Hitter::Ai;
                lastHitter = usePlayer ? Hitter::Player : Hitter::Ai;
                ++rally;
                if (rally > bestRally) bestRally = rally;
                aiReactTimer = usePlayer ? aiProfile.reactionDelay : 0.0f;
                if (usePlayer) ev.playerHit = true;
                else ev.aiHit = true;
            }
        }

        // Ball escaped past the outer circle edge: round ends.
        if (r > kArenaRadius + kBallRadius * 1.25f) {
            const bool playerWon = lastHitter == Hitter::Player;
            if (playerWon) ++playerScore;
            else ++aiScore;
            lastRoundWinner = playerWon ? Hitter::Player : Hitter::Ai;
            ++roundsPlayed;
            ev.roundEnd = true;
            if (roundsPlayed >= kTotalRounds) {
                phase = Phase::MatchOver;
                ev.matchEnd = true;
            } else {
                phase = Phase::RoundOver;
                phaseTimer = kRoundPause;
            }
            break;
        }
    }

    // Record compact fixed-size motion trail (zero heap allocations).
    trailAccum += dt;
    if (trailAccum >= 0.014f && phase == Phase::Playing) {
        trailAccum = 0.0f;
        const int keep = std::min(trailCount, kTrailLen - 1);
        for (int i = keep; i > 0; --i) {
            trailX[i] = trailX[i - 1];
            trailY[i] = trailY[i - 1];
        }
        trailX[0] = ballX;
        trailY[0] = ballY;
        if (trailCount < kTrailLen) ++trailCount;
    }

    return ev;
}

}  // namespace pong
