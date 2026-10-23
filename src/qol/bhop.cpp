// Momentum movement ("bunnyhopping") built on Harry's own movement code.
//
// How Harry moves (harrymove.cpp, see docs/engine-notes.md "Harry movement"):
//   state       +0x3DC int16 (previous +0x3DE), time in state +0x3D0; state table 0x8EAB38
//               (0x30 per state: +4 name, +0x10 logic, +0x14 animation, +0x18 exit, +0x1C next)
//   velocity    +0x330/+0x334 (ground plane X/Y, world Z is up), speed |v| +0x344
//   stick       +0xB80 forward, +0xB84 sideways; camera axes +0x440 (A) and +0x44C (B):
//               wanted velocity = max * (side*A - forward*B)
//   position    +0x870
//   On the ground (DoMoveWalkRun 0x4D2260) v eases toward stick*_maxGroundSpeed at rate 4/s
//   (8-20 with no input); in the air (0x4CF440, called by jumping/double jump/falling) v eases
//   toward stick*_maxAirSpeed at rate 20/s. So the air is fully steerable but has no momentum:
//   whatever the speed at take-off, Harry is at 22 units/s a few frames later.
//   The jump itself (0x4D0FD0) keeps v and the take-off speed; jumpintro (state 26) only plays
//   the crouch animation. Ball roll (state 99) is a Havok ball started at
//   min(speed, _maxRollSpeed); walkrun starts from v = 0 after it.
//
// What this adds (all optional, [Movement]):
//   - Air momentum: above the normal air speed nothing slows Harry in the air; below it the
//     original air control is kept, so ordinary platforming feels the same.
//   - Air strafing (Source style): holding a sideways direction while turning the camera adds
//     speed along the wish direction up to AirCap, so S-shaped strafing gains speed.
//   - Hops: jumping again within a few frames of landing keeps the speed (the ground only eases
//     velocity toward the run speed at 4/s); AutoHop re-jumps while Jump is held, JumpBuffer
//     accepts a press shortly before landing.
//   - Speed jumps: extra jump height for speed above running speed.
//   - Rolls keep momentum: the ball roll starts at the current speed (not capped at 27) and the
//     roll's speed is handed back to walkrun at its end, so roll -> jump chains carry speed.
//   - Super Run (the shaman's upgrade; heroic slot +0x191C, its button sets +0xBE4 and the ground
//     move then runs at _maxSuperRunSpeed while the gauge +0x1618 lasts, +0x704 = running) carries
//     into hops like any other speed, and pressed in the air it is an air dash: once per jump,
//     the velocity turns to the wanted direction at Super Run speed or more, and the next hop
//     counts as a combo.
// Everything is applied by feeding Harry's original functions different inputs (stick, speed
// caps), never by moving him directly, so collision, animation and state logic stay the game's.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../input/bindings.h"
#include "../input/input.h"

namespace tutorials { bool Show(const char* id); }
namespace overlay { bool IsOpen(); }

namespace bhop {
namespace {

constexpr uintptr_t kAirMove = 0x4CF440;
constexpr uintptr_t kStateTable = 0x8EAB38;
constexpr uintptr_t g_dt = 0x8FB968;
constexpr uintptr_t g_maxGround = 0x8EDF9C, g_maxAir = 0x8EDFA0, g_maxSuperJump = 0x8EDFA4, g_jumpHeight = 0x8EDFA8,
                    g_maxRoll = 0x8EE01C, g_maxSuperRun = 0x8EE018;

enum State : int16_t {
    kWalkRun = 8, kJumping = 9, kLanding = 10, kFalling = 11, kJumpIntro = 26, kDoubleJump = 27, kBallRoll = 99,
};

using Fn_t = void(__fastcall*)(void* h);
using Ease_t = float(__cdecl*)(float target, float current, float rate, float eps);
const auto Ease = reinterpret_cast<Ease_t>(0x650240);
Fn_t oAir = nullptr;
Fn_t oFalling = nullptr, oLanding = nullptr;
Fn_t oWalkRun = nullptr, oJumping = nullptr, oJumpIntro = nullptr, oBallRoll = nullptr, oDoubleJump = nullptr;

inline float& F(void* h, int o) { return *reinterpret_cast<float*>(static_cast<char*>(h) + o); }
inline int16_t& S16(void* h, int o) { return *reinterpret_cast<int16_t*>(static_cast<char*>(h) + o); }
inline float& G(uintptr_t a) { return *reinterpret_cast<float*>(a); }

bool On() { return g_cfg.bhop; }
// [Movement] MaxSpeed in multiples of run speed; 0 (default) = no limit, like Source (a safety
// ceiling of 60 x run speed keeps the collision code from being outrun)
float TopSpeed() { return (g_cfg.bhopMaxSpeed > 0.5f ? g_cfg.bhopMaxSpeed : 60.0f) * G(g_maxGround); }

// ------------------------------------------------------------------ shared tracking
struct Track {
    int16_t lastState = -1;
    double landedAt = -1;     // time of the last air -> ground transition
    double jumpPressedAt = -1;
    bool jumpWasDown = false;
    float landV[2] = {0, 0};  // horizontal velocity on the last air frame
    int chain = 0;            // consecutive hops
    bool hopIntro = false;    // the next jumpintro is a hop (shorten it)
    bool airborne = false;    // an air frame ran since the last hop (boost once per landing)
    float rollSpeed = 0;      // last ball-roll speed
    float rollEntry = 0;      // speed when the roll started (the ball takes a moment to spin up)
    float rollDir[2] = {0, 0};
    float groundSpeed = 0;    // walkrun's speed on its last frame (the roll's entry speed)
    float groundDir[2] = {0, 0};
    bool rollHandoff = false;
    bool usedDouble = false;  // the air phase that just ended had a double jump (combo boost)
    bool fromRoll = false;    // the air phase that just ended was a roll-jump (combo boost)
    bool pendingFromRoll = false;
    float comboShown = 0;     // last boost multiplier (debug)
    bool rollJumped = false;  // the ball jumped (the game's own Jump in a roll) during this roll
    bool dashUsed = false;    // air dash spent this air phase
    bool dashWasDown = false;
    bool fromDash = false;    // the air phase that just ended had an air dash (combo boost)
};
Track g_t;

double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

// Jump held: the game's controller bit, or the bound keys/buttons themselves. The ball roll's
// controller doesn't pass Jump on (the bit stays 0 while rolling), which is what made roll-jumps
// impossible: the press was never seen.
bool JumpDown() {
    if (input::GetMonitor().buttons & 0x40) return true;
    const bindings::Bind& b = bindings::g_binds[8];
    return input::RawDown(b.primary) || input::RawDown(b.secondary);
}

bool InAirState(int16_t s) { return s == kJumping || s == kDoubleJump || s == kFalling; }

void SwitchState(void* h, int state) {
    using Switch_t = void(__thiscall*)(void*, int, char);
    void** vt = *reinterpret_cast<void***>(h);
    reinterpret_cast<Switch_t>(vt[0x198 / 4])(h, state, 1);
}

// Call at the top of every hooked state logic; returns true on the first frame of a state.
bool TrackFrame(void* h) {
    const int16_t s = S16(h, 0x3DC);
    bool entered = false;
    const double now = Now();
    const bool down = JumpDown();
    if (down && !g_t.jumpWasDown) g_t.jumpPressedAt = now;
    if (g_cfg.debugInputLog) {
        static uint32_t lastB = 0;
        const uint32_t b = input::GetMonitor().buttons;
        if (b != lastB) LOG("bhop: state %d buttons %08X", S16(h, 0x3DC), static_cast<unsigned>(b)), lastB = b;
    }
    g_t.jumpWasDown = down;
    if (s != g_t.lastState) {
        if (InAirState(g_t.lastState) && (s == kWalkRun || s == kLanding)) {
            g_t.landedAt = now;
            const float vx = g_t.landV[0], vy = g_t.landV[1];
            if (g_cfg.bhop && std::sqrt(vx * vx + vy * vy) > 0.95f * G(g_maxGround)) tutorials::Show("bhop");
        }
        if (s == kBallRoll && g_cfg.bhopRollJump) tutorials::Show("rolljump");
        if (!InAirState(s)) g_t.dashUsed = false;
        g_t.lastState = s;
        entered = true;
    }
    return entered;
}

// ------------------------------------------------------------------ air
// Runs the original air move with a stick/speed cap that makes it produce `v` exactly.
void RunAirWith(void* h, float vx, float vy, uintptr_t capGlobal) {
    float& f0 = F(h, 0xB80);
    float& f1 = F(h, 0xB84);
    const float s0 = f0, s1 = f1, cap = G(capGlobal);
    const float ax = F(h, 0x440), ay = F(h, 0x444), bx = F(h, 0x44C), by = F(h, 0x450);
    // v = m * (s1*A - s0*B)  ->  solve [A  -B] [s1 s0]^T = v/m with m = |v|
    const float m = std::sqrt(vx * vx + vy * vy);
    float n1 = 0, n0 = 0;
    const float det = ax * (-by) - (-bx) * ay;
    if (m > 1e-4f && std::fabs(det) > 1e-4f) {
        const float ux = vx / m, uy = vy / m;
        n1 = (ux * (-by) - (-bx) * uy) / det;
        n0 = (ax * uy - ay * ux) / det;
    }
    f1 = n1;
    f0 = n0;
    G(capGlobal) = m > 1e-4f ? m : cap;
    F(h, 0x330) = vx;
    F(h, 0x334) = vy;
    oAir(h);
    f0 = s0;
    f1 = s1;
    G(capGlobal) = cap;
}

void __fastcall Air_Hook(void* h) {
    const int16_t s = S16(h, 0x3DC);
    if (!On() || (s != kJumping && s != kDoubleJump && s != kFalling)) {
        oAir(h);
        return;
    }
    const uintptr_t capG = s == kDoubleJump ? g_maxSuperJump : g_maxAir;
    const float maxA = G(capG);
    const float dt = G(g_dt);
    // tips: the Super Run (heroic slot +0x191C owned) can dash in the air; strafing at speed
    if (g_cfg.bhopAirDash && *reinterpret_cast<uint8_t*>(static_cast<char*>(h) + 0x191C)) tutorials::Show("airdash");
    else if (g_cfg.bhopAirStrafe && F(h, 0x344) > maxA * 1.05f) tutorials::Show("strafe");
    // air dash: the Super Run button (+0xBE4, only set when the upgrade is owned), pressed in the air
    {
        const bool down = *reinterpret_cast<int32_t*>(static_cast<char*>(h) + 0xBE4) != 0;
        if (down && !g_t.dashWasDown && g_cfg.bhopAirDash && !g_t.dashUsed) {
            float vx = F(h, 0x330), vy = F(h, 0x334);
            const float sp = std::sqrt(vx * vx + vy * vy);
            const float s0 = F(h, 0xB80), s1 = F(h, 0xB84);
            float dx = s1 * F(h, 0x440) - s0 * F(h, 0x44C), dy = s1 * F(h, 0x444) - s0 * F(h, 0x450);
            float n = std::sqrt(dx * dx + dy * dy);
            if (n < 1e-3f) dx = vx, dy = vy, n = sp;                          // no stick: keep going
            if (n < 1e-3f) dx = -F(h, 0x850), dy = -F(h, 0x854), n = std::sqrt(dx * dx + dy * dy);  // standing: facing
            if (n > 1e-3f) {
                float ns = sp * (1.0f + g_cfg.bhopAirDashBoost);
                if (ns < G(g_maxSuperRun)) ns = G(g_maxSuperRun);
                const float limit = TopSpeed();
                if (ns > limit) ns = limit;
                F(h, 0x330) = dx / n * ns;
                F(h, 0x334) = dy / n * ns;
                F(h, 0x344) = ns;
                g_t.dashUsed = true;
                g_t.fromDash = true;
                if (g_cfg.debugInputLog) LOG("bhop: air dash %.1f -> %.1f", sp, ns);
            }
        }
        g_t.dashWasDown = down;
    }
    // roll -> air (crouch let go while the ball was off the ground, or the ball's own jump ended
    // the roll): the air phase starts with the roll's speed
    if (g_t.rollHandoff && g_cfg.bhopRollMomentum && g_t.rollSpeed > 1.0f) {
        g_t.rollHandoff = false;
        float ns = g_t.rollSpeed * (g_t.rollJumped && g_cfg.bhopRollJump ? 1.0f + g_cfg.bhopRollJumpBoost : 1.0f);
        const float limit = TopSpeed();
        if (ns > limit) ns = limit;
        F(h, 0x330) = g_t.rollDir[0] * ns;
        F(h, 0x334) = g_t.rollDir[1] * ns;
        F(h, 0x344) = ns;
        if (g_t.rollJumped && g_cfg.bhopRollJump) g_t.fromRoll = true;  // the next hop gets the roll combo
        if (g_cfg.debugInputLog) LOG("bhop: roll -> air at %.1f", ns);
    }
    g_t.rollHandoff = false;
    const float vx = F(h, 0x330), vy = F(h, 0x334);
    const float sp = std::sqrt(vx * vx + vy * vy);
    // the original wanted velocity (stick in camera space times the air speed) and its easing
    const float s0 = F(h, 0xB80), s1 = F(h, 0xB84);
    const float tx = maxA * (s1 * F(h, 0x440) - s0 * F(h, 0x44C));
    const float ty = maxA * (s1 * F(h, 0x444) - s0 * F(h, 0x450));
    const float rate = (s == kJumping) ? 20.0f : (F(h, 0x3D0) < 1.0f ? F(h, 0x3D0) * 8.0f : 8.0f);
    const float v1x = Ease(tx, vx, rate, 0.01f), v1y = Ease(ty, vy, rate, 0.01f);
    const float wish = std::sqrt(tx * tx + ty * ty);
    const float limit = TopSpeed();
    float nx = v1x, ny = v1y;
    bool strafing = false;
    if (g_cfg.bhopAirStrafe) {
        // Source's PM_AirAccelerate, exactly: the wish direction (any mix of keys, turned by the
        // camera) may only add speed along itself up to AirStrafeCap, at AirAccelerate * wishspeed
        // per second; nothing else changes the velocity in the air (no drag, no steering).
        float ax = vx, ay = vy;
        if (wish > 1e-3f) {
            const float wx = tx / wish, wy = ty / wish;
            const float capped = wish < g_cfg.bhopAirCap ? wish : g_cfg.bhopAirCap;
            const float add = capped - (vx * wx + vy * wy);
            if (add > 0) {
                float acc = g_cfg.bhopAirAccel * wish * dt;
                if (acc > add) acc = add;
                ax += acc * wx;
                ay += acc * wy;
            }
            strafing = true;
        }
        // Slower than a run (a standing or walking jump), the game's own air control fades in so
        // ordinary platforming still reaches its ledges; from a run upward it is pure Source.
        float w = 0;
        if (g_cfg.bhopAirControl) {
            w = (maxA - sp) / (0.35f * maxA);
            w = w < 0 ? 0 : (w > 1 ? 1 : w);
        }
        nx = ax + (v1x - ax) * w;
        ny = ay + (v1y - ay) * w;
    } else if (sp > maxA * 1.01f) {
        // momentum only: no drag above the air speed; the velocity follows the wanted direction
        nx = vx, ny = vy;
        if (wish > 1e-3f && g_cfg.bhopAirTurn > 0) {
            const float n = sp;
            const float a0 = std::atan2(ny, nx), a1 = std::atan2(ty, tx);
            float da = a1 - a0;
            while (da > 3.14159265f) da -= 6.2831853f;
            while (da < -3.14159265f) da += 6.2831853f;
            if (std::fabs(da) < 2.4f) {  // not when pulling back (that brakes)
                const float step = g_cfg.bhopAirTurn * dt;
                const float ang = a0 + (da > step ? step : (da < -step ? -step : da));
                nx = n * std::cos(ang);
                ny = n * std::sin(ang);
            }
        }
    }
    {
        const float n2 = std::sqrt(nx * nx + ny * ny);
        if (n2 > limit && n2 > 1e-4f) nx *= limit / n2, ny *= limit / n2;
    }
    if (g_cfg.debugInputLog) {
        static DWORD next = 0;
        if (GetTickCount() >= next) {
            next = GetTickCount() + 200;
            LOG("bhop: st %d v %.2f %.2f wish %.2f %.2f source %d -> %.2f %.2f", s, vx, vy, tx, ty, strafing ? 1 : 0, nx, ny);
        }
    }
    RunAirWith(h, nx, ny, capG);
    g_t.landV[0] = F(h, 0x330);
    g_t.landV[1] = F(h, 0x334);
    g_t.airborne = true;
}

// ------------------------------------------------------------------ states
// Re-jump right after landing: the landing speed is restored (the ground only had a frame or two
// to slow Harry down), each chained hop adds HopBoost, and the crouch before the jump is skipped.
bool TryHop(void* h) {
    const double now = Now();
    if (g_t.landedAt <= 0 || now - g_t.landedAt > g_cfg.bhopWindow) {
        if (g_t.landedAt > 0 && now - g_t.landedAt > g_cfg.bhopWindow) g_t.chain = 0;
        return false;
    }
    const bool buffered = g_t.jumpPressedAt > 0 && now - g_t.jumpPressedAt < g_cfg.bhopJumpBuffer + g_cfg.bhopWindow &&
                          g_t.jumpPressedAt >= g_t.landedAt - g_cfg.bhopJumpBuffer;
    if (!((g_cfg.bhopAutoHop && JumpDown()) || buffered)) return false;
    const double landed = g_t.landedAt;
    g_t.landedAt = -1;
    g_t.jumpPressedAt = -1;
    float vx = g_t.landV[0], vy = g_t.landV[1];
    float sp = std::sqrt(vx * vx + vy * vy);
    const float maxG = G(g_maxGround), limit = TopSpeed();
    // Source's ground friction (adrianb.io/2015/02/14/bunnyhop.html): each ground frame takes
    // speed * friction * dt off, except the landing frame itself, so only a jump on that frame keeps
    // everything. Per-frame drops over the time on the ground are exp(-friction * t); the ground
    // acceleration still brings Harry back up to a run, so never below what he has now.
    if (g_cfg.bhopFriction > 0 && sp > 1e-3f) {
        const float onGround = static_cast<float>(now - landed) - G(g_dt);
        if (onGround > 0) {
            const float cur = std::sqrt(F(h, 0x330) * F(h, 0x330) + F(h, 0x334) * F(h, 0x334));
            float ns = sp * std::exp(-g_cfg.bhopFriction * onGround);
            if (ns < cur) ns = cur;
            if (ns < sp) vx *= ns / sp, vy *= ns / sp, sp = ns;
        }
    }
    if (sp > 0.8f * maxG && g_t.airborne) {
        g_t.airborne = false;
        ++g_t.chain;
        // combo: a hop right after a double jump (or out of a roll-jump) is worth more
        float boost = g_cfg.bhopHopBoost;
        if (g_t.usedDouble) boost *= g_cfg.bhopDoubleBoost;
        if (g_t.fromRoll) boost *= g_cfg.bhopRollBoost;
        if (g_t.fromDash) boost *= g_cfg.bhopRollBoost;  // a dash in the air before this hop: combo
        g_t.comboShown = boost;
        float ns = sp * (1.0f + boost);
        if (ns > limit) ns = limit;
        vx *= ns / sp;
        vy *= ns / sp;
        sp = ns;
        F(h, 0x330) = vx;
        F(h, 0x334) = vy;
        F(h, 0x344) = sp;
    }
    if (g_cfg.debugInputLog) LOG("bhop: hop %d speed %.1f (boost %.2f%s%s)", g_t.chain, sp, g_t.comboShown,
                                 g_t.usedDouble ? ", after double jump" : "", g_t.fromRoll ? ", after roll-jump" : "");
    g_t.usedDouble = false;
    g_t.fromDash = false;
    g_t.fromRoll = g_t.pendingFromRoll;  // the hop after a roll-jump gets the roll combo
    g_t.pendingFromRoll = false;
    g_t.hopIntro = true;
    SwitchState(h, kJumpIntro);
    return true;
}

void __fastcall WalkRun_Hook(void* h) {
    TrackFrame(h);
    {
        const float vx = F(h, 0x330), vy = F(h, 0x334), n = std::sqrt(vx * vx + vy * vy);
        g_t.groundSpeed = n;
        if (n > 1e-3f) g_t.groundDir[0] = vx / n, g_t.groundDir[1] = vy / n;
    }
    if (On() && S16(h, 0x3DC) == kWalkRun) {
        // roll -> walkrun: hand the roll's speed over (walkrun starts from v = 0 otherwise)
        if (g_t.rollHandoff) {
            g_t.rollHandoff = false;
            if (g_cfg.bhopRollMomentum && g_t.rollSpeed > 1.0f) {
                F(h, 0x330) = g_t.rollDir[0] * g_t.rollSpeed;
                F(h, 0x334) = g_t.rollDir[1] * g_t.rollSpeed;
                F(h, 0x344) = g_t.rollSpeed;
                g_t.landedAt = Now();  // a hop window after a roll as well
            }
        }
        if (TryHop(h)) return;
    }
    oWalkRun(h);
}

void __fastcall JumpIntro_Hook(void* h) {
    const bool first = TrackFrame(h);
    oJumpIntro(h);
    // the crouch before a jump stands Harry still; with speed, make it short
    if (On() && first && S16(h, 0x3DC) == kJumpIntro) {
        if (g_t.hopIntro && g_cfg.bhopInstantHop)
            F(h, 0x3D4) = 0.0f;  // hop: no crouch, jump on the next frame
        else if (F(h, 0x344) > G(g_maxGround) * 1.05f)
            F(h, 0x3D4) *= 0.35f;
        g_t.hopIntro = false;
    }
}

void SpeedJump(void* h, Fn_t orig, bool first) {
    // first frame of the jump: extra height for speed above running speed
    const float maxG = G(g_maxGround);
    const float sp = F(h, 0x344);
    const float jh = G(g_jumpHeight);
    if (On() && first && g_cfg.bhopSpeedJump > 0 && sp > maxG)
        G(g_jumpHeight) = jh * (1.0f + g_cfg.bhopSpeedJump * (sp - maxG) / maxG);
    orig(h);
    G(g_jumpHeight) = jh;
}

// Jump pressed in the air: the game turns every press into the double jump (+0xBB4 = Jump pressed
// this frame, read by ReadInputs 0x4B0CFB; jumping logic 0x4D13BB switches to state 27). Close to
// landing (and after the double jump, which cannot be repeated) the press is kept as a buffered hop
// instead, so manual hopping with a key or the mouse wheel does not burn the press on a double jump.
void AirPress(void* h, bool canDouble) {
    int32_t& pressed = *reinterpret_cast<int32_t*>(static_cast<char*>(h) + 0xBB4);
    if (!On() || !pressed) return;
    // (0.16 also kept presses within LatePressWindow of the jump's expected end, but that end is
    // only the jump animation's length: landing higher or lower, or a speed jump, moved it and
    // double jumps were lost. Now a press is a double jump whenever one is possible, unless
    // HopPressWindow (default off) is set.)
    const float t = F(h, 0x3D0), len = F(h, 0x3D4);
    const bool descending = len > 0.0f && t > 0.5f * len;
    const bool nearGround = g_cfg.bhopLateWindow > 0 && descending && len - t < g_cfg.bhopLateWindow;
    if (!canDouble || nearGround) {
        pressed = 0;  // no double jump: remember the press for the landing
        g_t.jumpPressedAt = Now();
    }
}

void __fastcall Jumping_Hook(void* h) {
    const bool first = TrackFrame(h);
    if (first) g_t.usedDouble = false;
    if (!first) AirPress(h, true);
    SpeedJump(h, oJumping, first);
}
void __fastcall DoubleJump_Hook(void* h) {
    const bool first = TrackFrame(h);
    if (first) g_t.usedDouble = true;
    else AirPress(h, false);
    SpeedJump(h, oDoubleJump, first);
}
void __fastcall Falling_Hook(void* h) {
    TrackFrame(h);
    oFalling(h);
}
void __fastcall Landing_Hook(void* h) {
    TrackFrame(h);
    if (On() && S16(h, 0x3DC) == kLanding && TryHop(h)) return;
    oLanding(h);
}

void __fastcall BallRoll_Hook(void* h) {
    const bool first = TrackFrame(h);
    if (first) {
        // the roll's own speed lives in its Havok ball (+0x344 reads 0 while rolling): start from
        // the speed walkrun had when the roll began
        g_t.rollEntry = std::max(F(h, 0x344), g_t.groundSpeed);
        g_t.rollSpeed = g_t.rollEntry;
        const float dx = F(h, 0x330), dy = F(h, 0x334);
        const float n = std::sqrt(dx * dx + dy * dy);
        if (n > 1e-3f) g_t.rollDir[0] = dx / n, g_t.rollDir[1] = dy / n;
        else g_t.rollDir[0] = g_t.groundDir[0], g_t.rollDir[1] = g_t.groundDir[1];
    }
    // Jump while rolling is the game's own: the ball hops and Harry stays in the roll until Crouch is
    // let go (0x4E1D8F: Jump pressed sets the ball's upward speed). Only remember that it happened:
    // when the roll then ends in the air, the air phase gets the roll's speed (+RollJumpBoost) and
    // the hop after it the roll combo (see Air_Hook / WalkRun_Hook).
    if (first) g_t.rollJumped = false;
    if (!first && *reinterpret_cast<int32_t*>(static_cast<char*>(h) + 0xBB4)) {
        g_t.rollJumped = true;
        if (g_cfg.debugInputLog) LOG("bhop: ball jump at roll speed %.1f", g_t.rollSpeed);
    }
    const float cap = G(g_maxRoll);
    if (On() && g_cfg.bhopRollMomentum && first && F(h, 0x344) > cap) G(g_maxRoll) = F(h, 0x344);
    oBallRoll(h);
    G(g_maxRoll) = cap;
    if (S16(h, 0x3DC) == kBallRoll) {
        g_t.rollSpeed = F(h, 0x344) > 0.9f * g_t.rollEntry ? F(h, 0x344) : 0.9f * g_t.rollEntry;
        const float dx = F(h, 0x850), dy = F(h, 0x854);
        const float n = std::sqrt(dx * dx + dy * dy);
        if (n > 1e-3f) g_t.rollDir[0] = dx / n, g_t.rollDir[1] = dy / n;
    } else {
        g_t.rollHandoff = true;  // left the roll this frame
    }
}

// ------------------------------------------------------------------ vines
// Vine swing (state 57, 0x4DA780) only turns into climbing (73 vineclimb) when the swing has died
// down (+0x18A8 == 0) and the stick's forward axis (+0xB88, raw, not camera-turned) is past 0.2 up
// (while there is vine above, +0x1AC of the vine > 1) or down (below 23). While swinging, up and
// down pump the swing instead, so climbing meant waiting for the vine to stop. Holding the vine
// climb button ([Movement] VineClimbButton: a controller button bit, default Crouch 0x10; 0 = up/down
// always climb) stops the swing so up/down climb straight away.
void FeedRope(void* h);
Fn_t oVineSwing = nullptr;
void __fastcall VineSwing_Hook(void* h) {
    if (g_cfg.vineClimb && F(h, 0x3D0) > 1.0f) tutorials::Show("vineclimb");
    const uint32_t bit = static_cast<uint32_t>(g_cfg.vineClimbButton);
    const bool mod = bit == 0 || (input::GetMonitor().buttons & bit) != 0 || input::RopeHeld();
    if (g_cfg.vineClimb && mod) FeedRope(h);  // rope keys climb only with the climb button while swinging
    if (g_cfg.vineClimb && mod && std::fabs(F(h, 0xB88)) > 0.2f && F(h, 0x3D0) > 0.1f) F(h, 0x18A8) = 0.0f;
    oVineSwing(h);
}

// ------------------------------------------------------------------ rope (vine) keys
// Climbing a vine reads Harry's *hands* axis (+0xB88 = right stick Y, 0x4B0B4A: 0x6624C0(1, 1)),
// which on a keyboard are the item keys, not the movement keys. [Controls] RopeUpKey / RopeDownKey
// (default W / S) feed that axis while Harry is on a vine: on a hanging or climbing vine they slide
// him up and down; while swinging they still pump the swing unless the vine climb button is held
// (then they stop the swing and climb, like the stick).
Fn_t oVineClimb = nullptr, oVineToIdle = nullptr, oVineIdle = nullptr;
float RopeAxis() {
    // with a modifier set, input.cpp feeds the hands axis while it is held (RopeModifier)
    if (!g_cfg.ropeKeys || g_cfg.ropeModKey || overlay::IsOpen()) return 0.0f;
    return (input::RawDown(g_cfg.ropeUpKey) ? 1.0f : 0.0f) - (input::RawDown(g_cfg.ropeDownKey) ? 1.0f : 0.0f);
}
void FeedRope(void* h) {
    const float a = RopeAxis();
    if (a != 0.0f && std::fabs(F(h, 0xB88)) < 0.2f) F(h, 0xB88) = a;
}
void __fastcall VineClimb_Hook(void* h) {
    FeedRope(h);
    oVineClimb(h);
}
void __fastcall VineToIdle_Hook(void* h) {
    FeedRope(h);
    oVineToIdle(h);
}
void __fastcall VineIdle_Hook(void* h) {
    FeedRope(h);
    oVineIdle(h);
}

// ------------------------------------------------------------------ water momentum
// Swimming (state 54, move 0x4D7760) keeps a stroke speed +0x8F8 that the speed +0x344 eases to
// (rate 3); it is cut to a quarter on entry, loses (speed^2 * 0.05 + 5)/s and is capped at 25, and
// the velocity is speed along the facing. So any dive stopped dead. [Movement] WaterMomentum keeps
// the horizontal speed Harry hits the water with and lets it fade like a glide (half-life about
// WaterGlide seconds), steering with the facing as usual; below the swim speed the game's own
// strokes take over again.
Fn_t oSwim = nullptr;
float g_carry = 0.0f;
void __fastcall Swim_Hook(void* h) {
    if (!g_cfg.waterMomentum) {
        g_carry = 0.0f;
        oSwim(h);
        return;
    }
    const bool first = *reinterpret_cast<uint8_t*>(static_cast<char*>(h) + 0x3D9) == 0;
    if (first) {
        const float vx = F(h, 0x330), vy = F(h, 0x334);
        const float v = std::sqrt(vx * vx + vy * vy);
        g_carry = std::isfinite(v) && v > 8.0f ? std::min(v, 200.0f) : 0.0f;
    }
    if (g_carry > 0.0f) {
        F(h, 0x8F8) = g_carry;  // stroke target and speed start at the carried speed
        F(h, 0x344) = std::max(F(h, 0x344), g_carry);
    }
    oSwim(h);
    if (g_carry > 0.0f) {
        float dt = *reinterpret_cast<float*>(g_dt);
        if (!(dt > 0 && dt < 0.25f)) dt = 1.0f / 60;
        const float glide = g_cfg.waterGlide > 0.1f ? g_cfg.waterGlide : 0.1f;
        g_carry *= std::exp(-0.6931f / glide * dt);
        g_carry -= 1.5f * dt;
        if (g_carry <= F(h, 0x8F8) || g_carry < 4.0f) g_carry = 0.0f;  // the strokes are faster now
    }
}

bool HookState(int state, Fn_t hook, Fn_t* orig) {
    const uintptr_t slot = kStateTable + static_cast<uintptr_t>(state) * 0x30 + 0x10;
    *orig = *reinterpret_cast<Fn_t*>(slot);
    if (!*orig) return false;
    const uintptr_t to = reinterpret_cast<uintptr_t>(hook);
    return patch::Write(slot, &to, 4);
}

}  // namespace

void Install() {
    // state table sanity: walkrun's logic is 0x4D7610, jumping's 0x4D1390
    if (*reinterpret_cast<uint32_t*>(kStateTable + 8 * 0x30 + 0x10) != 0x4D7610 ||
        *reinterpret_cast<uint32_t*>(kStateTable + 9 * 0x30 + 0x10) != 0x4D1390) {
        LOG("bhop: Harry state table not as expected, not installed");
        return;
    }
    oAir = reinterpret_cast<Fn_t>(patch::Detour(kAirMove, "55 8B EC 81 EC DC 00 00 00", reinterpret_cast<void*>(&Air_Hook)));
    int n = 0;
    n += HookState(kWalkRun, WalkRun_Hook, &oWalkRun);
    n += HookState(kJumping, Jumping_Hook, &oJumping);
    n += HookState(kJumpIntro, JumpIntro_Hook, &oJumpIntro);
    n += HookState(kDoubleJump, DoubleJump_Hook, &oDoubleJump);
    n += HookState(kBallRoll, BallRoll_Hook, &oBallRoll);
    n += HookState(kFalling, Falling_Hook, &oFalling);
    n += HookState(kLanding, Landing_Hook, &oLanding);
    LOG("bhop: air move %s, %d/7 states hooked (%s)", oAir ? "hooked" : "NOT hooked", n, g_cfg.bhop ? "on" : "off");
    if (*reinterpret_cast<uint32_t*>(kStateTable + 57 * 0x30 + 0x10) == 0x4DA780 && HookState(57, VineSwing_Hook, &oVineSwing))
        LOG("bhop: vine climbing button hooked (button bit %02X)", static_cast<unsigned>(g_cfg.vineClimbButton));
    auto at = [](int st) { return *reinterpret_cast<uint32_t*>(kStateTable + st * 0x30 + 0x10); };
    if (at(73) == 0x4DD630 && at(97) == 0x4DDE60 && at(98) == 0x4DE210) {
        int r = HookState(73, VineClimb_Hook, &oVineClimb) + HookState(97, VineToIdle_Hook, &oVineToIdle) + HookState(98, VineIdle_Hook, &oVineIdle);
        LOG("bhop: rope keys %s (%d/3 vine states)", g_cfg.ropeKeys ? "on" : "off", r);
    }
    if (at(54) == 0x4D7E30 && HookState(54, Swim_Hook, &oSwim))
        LOG("bhop: water momentum %s (glide %.1f s)", g_cfg.waterMomentum ? "on" : "off", g_cfg.waterGlide);
}

int Chain() { return g_t.chain; }

}  // namespace bhop
