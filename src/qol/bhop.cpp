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
// Everything is applied by feeding Harry's original functions different inputs (stick, speed
// caps), never by moving him directly, so collision, animation and state logic stay the game's.
#include <windows.h>

#include <cmath>
#include <cstdint>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../input/input.h"

namespace bhop {
namespace {

constexpr uintptr_t kAirMove = 0x4CF440;
constexpr uintptr_t kStateTable = 0x8EAB38;
constexpr uintptr_t g_dt = 0x8FB968;
constexpr uintptr_t g_maxGround = 0x8EDF9C, g_maxAir = 0x8EDFA0, g_maxSuperJump = 0x8EDFA4, g_jumpHeight = 0x8EDFA8,
                    g_maxRoll = 0x8EE01C;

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
    bool rollHandoff = false;
    bool usedDouble = false;  // the air phase that just ended had a double jump (combo boost)
    bool fromRoll = false;    // the air phase that just ended was a roll-jump (combo boost)
    bool pendingFromRoll = false;
    float comboShown = 0;     // last boost multiplier (debug)
};
Track g_t;

double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

bool JumpDown() { return (input::GetMonitor().buttons & 0x40) != 0; }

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
    g_t.jumpWasDown = down;
    if (s != g_t.lastState) {
        if (InAirState(g_t.lastState) && (s == kWalkRun || s == kLanding)) g_t.landedAt = now;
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
    const float vx = F(h, 0x330), vy = F(h, 0x334);
    const float sp = std::sqrt(vx * vx + vy * vy);
    // the original wanted velocity and its easing
    const float s0 = F(h, 0xB80), s1 = F(h, 0xB84);
    const float tx = maxA * (s1 * F(h, 0x440) - s0 * F(h, 0x44C));
    const float ty = maxA * (s1 * F(h, 0x444) - s0 * F(h, 0x450));
    const float rate = (s == kJumping) ? 20.0f : (F(h, 0x3D0) < 1.0f ? F(h, 0x3D0) * 8.0f : 8.0f);
    const float v1x = Ease(tx, vx, rate, 0.01f), v1y = Ease(ty, vy, rate, 0.01f);
    // Source-style air acceleration toward the wish direction
    float v2x = vx, v2y = vy;
    const float wish = std::sqrt(tx * tx + ty * ty);
    if (g_cfg.bhopAirStrafe && wish > 1e-3f) {
        const float wx = tx / wish, wy = ty / wish;
        const float cur = vx * wx + vy * wy;
        const float add = g_cfg.bhopAirCap - cur;
        if (add > 0) {
            float acc = g_cfg.bhopAirAccel * wish * dt;
            if (acc > add) acc = add;
            v2x += acc * wx;
            v2y += acc * wy;
        }
    }
    float n1 = std::sqrt(v1x * v1x + v1y * v1y), n2 = std::sqrt(v2x * v2x + v2y * v2y);
    const float limit = g_cfg.bhopMaxSpeed * G(g_maxGround);
    if (n2 > limit && n2 > 1e-4f) {
        v2x *= limit / n2;
        v2y *= limit / n2;
        n2 = limit;
    }
    // above the normal air speed: momentum (no drag, strafing); at the cap: strafing may push
    // past it; below: the game's own air control
    // Pure strafing at running speed (wish direction roughly across the velocity) uses the
    // Source rules too, otherwise the game's instant air control would just swing the velocity
    // round and nothing could be gained. Diagonal and forward/back input keep the original control.
    bool strafing = false;
    if (g_cfg.bhopAirStrafe && wish > 1e-3f && sp >= 0.9f * maxA) {
        const float d = (vx * tx + vy * ty) / (sp * wish);
        strafing = std::fabs(d) < 0.7f;
    }
    float nx = v1x, ny = v1y;
    if (sp > maxA * 1.01f || strafing) {
        nx = v2x, ny = v2y;
        // air steering at speed: turn the velocity toward the wanted direction without losing speed,
        // so high-speed hops can be aimed with the movement keys / camera
        if (!strafing && wish > 1e-3f && g_cfg.bhopAirTurn > 0) {
            const float n = std::sqrt(nx * nx + ny * ny);
            const float a0 = std::atan2(ny, nx), a1 = std::atan2(ty, tx);
            float da = a1 - a0;
            while (da > 3.14159265f) da -= 6.2831853f;
            while (da < -3.14159265f) da += 6.2831853f;
            if (std::fabs(da) < 2.4f) {  // not when pulling back (that brakes)
                const float step = g_cfg.bhopAirTurn * dt;
                const float a = a0 + (da > step ? step : (da < -step ? -step : da));
                nx = n * std::cos(a);
                ny = n * std::sin(a);
            }
        }
    }
    if (g_cfg.debugInputLog) {
        static DWORD next = 0;
        if (GetTickCount() >= next) {
            next = GetTickCount() + 200;
            LOG("bhop: st %d v %.2f %.2f wish %.2f %.2f strafe %d -> %.2f %.2f", s, vx, vy, tx, ty, strafing ? 1 : 0, nx, ny);
        }
    }
    (void)n1;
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
    g_t.landedAt = -1;
    g_t.jumpPressedAt = -1;
    float vx = g_t.landV[0], vy = g_t.landV[1];
    float sp = std::sqrt(vx * vx + vy * vy);
    const float maxG = G(g_maxGround), limit = g_cfg.bhopMaxSpeed * maxG;
    if (sp > 0.8f * maxG && g_t.airborne) {
        g_t.airborne = false;
        ++g_t.chain;
        // combo: a hop right after a double jump (or out of a roll-jump) is worth more
        float boost = g_cfg.bhopHopBoost;
        if (g_t.usedDouble) boost *= g_cfg.bhopDoubleBoost;
        if (g_t.fromRoll) boost *= g_cfg.bhopRollBoost;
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
    g_t.fromRoll = g_t.pendingFromRoll;  // the hop after a roll-jump gets the roll combo
    g_t.pendingFromRoll = false;
    g_t.hopIntro = true;
    SwitchState(h, kJumpIntro);
    return true;
}

void __fastcall WalkRun_Hook(void* h) {
    TrackFrame(h);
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
    const float t = F(h, 0x3D0), len = F(h, 0x3D4);
    const bool descending = len > 0.0f && t > 0.5f * len;
    const bool nearGround = descending && len - t < g_cfg.bhopLateWindow;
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
        g_t.rollEntry = F(h, 0x344);
        g_t.rollSpeed = g_t.rollEntry;
        const float dx = F(h, 0x330), dy = F(h, 0x334);
        const float n = std::sqrt(dx * dx + dy * dy);
        if (n > 1e-3f) g_t.rollDir[0] = dx / n, g_t.rollDir[1] = dy / n;
    }
    // roll-jump: Jump while rolling ends the roll the normal way (walkrun runs the roll's exit and
    // removes the Havok ball) and hops on the next frame with the roll's speed + RollJumpBoost.
    // (Switching straight from the ball to a jump leaves Harry pinned to the ground by the ball.)
    if (On() && g_cfg.bhopRollJump && !first && g_t.jumpPressedAt > 0 && Now() - g_t.jumpPressedAt < 0.25 &&
        g_t.rollSpeed > 0.5f * G(g_maxGround)) {
        const float limit = g_cfg.bhopMaxSpeed * G(g_maxGround);
        float ns = g_t.rollSpeed * (1.0f + g_cfg.bhopRollJumpBoost);
        if (ns > limit) ns = limit;
        SwitchState(h, kWalkRun);
        F(h, 0x330) = g_t.rollDir[0] * ns;
        F(h, 0x334) = g_t.rollDir[1] * ns;
        F(h, 0x344) = ns;
        g_t.landV[0] = F(h, 0x330);
        g_t.landV[1] = F(h, 0x334);
        g_t.airborne = false;      // no hop boost for the jump out of the roll itself
        g_t.landedAt = Now();      // hop window open now
        g_t.jumpPressedAt = Now(); // and the press is in it
        g_t.rollHandoff = false;
        g_t.pendingFromRoll = true;
        if (g_cfg.debugInputLog) LOG("bhop: roll-jump speed %.1f", ns);
        return;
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
}

int Chain() { return g_t.chain; }

}  // namespace bhop
