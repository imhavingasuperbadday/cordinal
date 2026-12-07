// Circle Pong: portable 360-degree circular ping pong engine (shared by Windows and Linux).
//
// Two curved paddles ride the outer rim of one large circle with no fixed team sides: both the
// player (starting at the bottom edge) and the AI opponent (starting at the top edge) can move
// freely all the way around the circumference. When paddle collision is enabled in Preferences,
// paddles physically collide and can push each other along the rim; when disabled, they pass
// through each other freely. A round ends when the ball escapes past the circle's edge (5 rounds
// total). AI difficulty is randomized from the session's Fun value (no difficulty slider).
#pragma once

#include <cstdint>

namespace pong {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kBottomAngle = kPi * 0.5f;   // player start (screen Y-down: bottom edge)
constexpr float kTopAngle = -kPi * 0.5f;     // opponent start (screen Y-down: top edge)

constexpr float kArenaRadius = 1.0f;
constexpr float kPaddleRadius = 0.958f;
constexpr float kPaddleThickness = 0.042f;
constexpr float kPaddleHalfArc = 0.245f;     // ~28 deg total arc per paddle
constexpr float kBallRadius = 0.032f;

constexpr int kTotalRounds = 5;
constexpr int kTrailLen = 10;

enum class Phase : uint8_t { Serving, Playing, RoundOver, MatchOver };
enum class Hitter : uint8_t { None, Player, Ai };

struct Input {
    bool left = false;          // move clockwise (left from bottom edge)
    bool right = false;         // move counter-clockwise (right from bottom edge)
    bool hasPointer = false;    // optional pointer angle aiming (slews at player max speed)
    float pointerAngle = kBottomAngle;
};

struct Paddle {
    float angle = 0;            // center angle on the rim, wrapped to (-pi, pi]
    float omega = 0;            // angular velocity (rad/s)
    float hitFlash = 0;         // decays 1 -> 0 after hitting the ball
};

struct AiProfile {
    float difficulty = 0.5f;    // [0, 1] randomized from mystery::FunValue()
    float maxSpeed = 4.0f;      // rad/s
    float accel = 26.0f;        // rad/s^2
    float reactionDelay = 0.04f;
    float aimSkill = 0.85f;
    float noiseAmp = 0.02f;
    float pushAggression = 0.65f;
    float anticipation = 0.75f;
};

// Discrete events emitted during Step() so the UI can trigger optional quiet sound feedback.
struct Events {
    bool playerHit = false;
    bool aiHit = false;
    bool paddleBump = false;
    bool roundEnd = false;
    bool matchEnd = false;
};

// Wraps an angle in radians into (-pi, pi].
float WrapAngle(float a);

// Shortest signed angular distance from `from` to `to` in (-pi, pi].
float AngleDiff(float from, float to);

// Predicts where a ray (bx, by) + t*(vx, vy) intersects the circle of radius `targetR` for t > 0.
bool PredictRimHit(float bx, float by, float vx, float vy, float targetR, float& outAngle, float& outTime);

struct Game {
    Phase phase = Phase::Serving;
    bool paused = false;
    bool collisionEnabled = false;

    int round = 1;              // 1..kTotalRounds
    int roundsPlayed = 0;       // 0..kTotalRounds
    int playerScore = 0;
    int aiScore = 0;
    int rally = 0;
    int bestRally = 0;
    Hitter lastHitter = Hitter::None;
    Hitter lastRoundWinner = Hitter::None;

    Paddle player{kBottomAngle, 0, 0};
    Paddle ai{kTopAngle, 0, 0};

    float ballX = 0, ballY = 0;
    float ballVx = 0, ballVy = 0;
    float serveAngle = kBottomAngle;
    float phaseTimer = 0;

    float bumpFlash = 0;
    float bumpAngle = 0;
    float rimPulse = 0;
    float rimPulseAngle = 0;
    Hitter rimPulseWho = Hitter::None;

    float playerHoldTime = 0;
    int playerHoldDir = 0;

    float trailX[kTrailLen]{};
    float trailY[kTrailLen]{};
    int trailCount = 0;
    float trailAccum = 0;

    AiProfile aiProfile{};
    float aiReactTimer = 0;
    float aiCachedNoise = 0;
    float aiTargetAngle = kTopAngle;
    uint32_t matchSalt = 1;
    uint32_t roundRng = 1;

    // Starts a fresh 5-round match, randomizing AI difficulty from the current Fun value.
    void NewMatch(bool collision, uint32_t salt);
    void StartRound(int roundIndex);
    Events Step(float dt, const Input& in);
};

}  // namespace pong
