// Momentum movement ("bunnyhopping") built on Harry's own movement code.
//
// How Harry moves (see docs/engine-notes.md "Harry movement"):
//   state       +0x3DC int16 (previous +0x3DE), time in state +0x3D0; state table 0x8EAB38
//               (0x30 per state: +4 name, +0x10 logic, +0x14 animation, +0x18 exit, +0x1C next)
//   velocity    +0x330/+0x334 (ground plane X/Y, world Z is up), speed |v| +0x344
//   stick       +0xB80 forward, +0xB84 sideways; camera axes +0x440 (A) and +0x44C (B):
//               wanted velocity +0x8EC = max * (side*A - forward*B)
//   On the ground (DoMoveWalkRun 0x4D2260, states 8 walkrun, 100 shield walk) v eases toward the
//   wanted velocity at 4/s (8-20 with no input); in the air (MoveInAir 0x4CF440: jumping, double jump,
//   falling, jump attack 49, double jump attack 90, shield jump 104, knockback 139) it eases at 20/s
//   (8/s, 5/s and a 10 cap in the double jump attack). JumpSetup (0x4D0FD0) keeps v and only sets the
//   height. So the game has no momentum: whatever the speed at take-off, Harry is back at 22 a few
//   frames later, and attacking in the air stops him.
//
// What this does (all optional, [Movement]): the two easing calls of each move are redirected to the
// Quake 3 / CPMA formulas (Source's air formula as an option), the same ones as the reference
// (github.com/alpharaoh/SourceMovement, a port of CPMA's bg_pmove.c):
//   ground   PM_Friction then PM_Accelerate toward the game's own wanted velocity (so walking, Super
//            Run, the shield, slopes and the speed keys all still set the wish speed). No friction on
//            the frame Harry jumps: a hop on the landing frame keeps everything, every frame later on
//            the ground costs speed like Quake.
//   air      CPMA PM_AirMove: acceleration only along the wish direction up to the wish speed (strafe
//            jumping with forward + side), sideways keys alone strafe Source-style (wish speed capped,
//            high acceleration), forward alone turns the velocity toward the camera (air control),
//            pulling back brakes. Below run speed the game's own air control fades back in so standing
//            and walking jumps platform as before.
//   jump     a press in the air that is not a double jump is queued for the landing; a press just
//            before landing counts (JumpBuffer); holding Jump hops at run speed or faster (HoldToHop).
// Abilities on top: every air state uses the air formulas (attacks and the shield jump keep the
// speed), every landing state can hop, the double jump turns the whole speed toward the direction
// held, the ball roll starts at and hands back the speed, the Super Run is an air dash, water keeps
// the dive's speed, and HopBoost (default 0) adds optional arcade combos.
// Harry is never moved directly: collision, gravity, animation and state logic stay the game's.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../input/bindings.h"
#include "../input/input.h"

namespace tutorials { bool Show(const char* id); }
namespace overlay { bool IsOpen(); }
namespace dev { int StateDepth(); }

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
    int groundFrames = 0;     // hop checks since then (the window is at least two frames at any frame rate)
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
    bool queued = false;      // a Jump press in the air that was not a double jump: hop on landing
};
Track g_t;
// the wish direction of the previous air frame: substeps turn it smoothly toward this frame's, so a
// long frame turns like many short ones (the camera moved during it, not all at its start)
float g_prevWishAng = 0;
bool g_prevWishValid = false;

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

// Air states (the air move runs in them) and the ground states a landing ends in.
bool InAirState(int16_t s) { return s == kJumping || s == kDoubleJump || s == kFalling || s == 49 || s == 90 || s == 104; }
bool LandState(int16_t s) { return s == kWalkRun || s == kLanding || s == 100 || s == 91 || s == 105; }

void SwitchState(void* h, int state) {
    using Switch_t = void(__thiscall*)(void*, int, char);
    void** vt = *reinterpret_cast<void***>(h);
    reinterpret_cast<Switch_t>(vt[0x198 / 4])(h, state, 1);
}

// Call at the top of every hooked state logic; returns true on the first frame of a state (the
// game's own flag +0x3D9, cleared by SwitchState, set after the state's first logic run). A landing
// is an air state followed directly by a landing state: +0x3DE is the state SwitchState left, so a
// jump that ends in a hit, a ledge grab or a cutscene and only later reaches walkrun is no landing.
bool TrackFrame(void* h) {
    const int16_t s = S16(h, 0x3DC);
    const bool entered = *reinterpret_cast<uint8_t*>(static_cast<char*>(h) + 0x3D9) == 0;
    const double now = Now();
    const bool down = JumpDown();
    if (down && !g_t.jumpWasDown) g_t.jumpPressedAt = now;
    if (g_cfg.debugInputLog) {
        static uint32_t lastB = 0;
        const uint32_t b = input::GetMonitor().buttons;
        if (b != lastB) LOG("bhop: state %d buttons %08X", S16(h, 0x3DC), static_cast<unsigned>(b)), lastB = b;
    }
    g_t.jumpWasDown = down;
    if (entered) {  // (in air states twice per first frame: Air_Hook too; nothing here minds)
        const int16_t prev = S16(h, 0x3DE);
        if (InAirState(prev) && LandState(s)) {
            g_t.landedAt = now;
            g_t.groundFrames = 0;
            const float vx = g_t.landV[0], vy = g_t.landV[1];
            if (g_cfg.debugInputLog) LOG("bhop: landed in %d from %d at %.2f", s, prev, std::sqrt(vx * vx + vy * vy));
            if (g_cfg.bhop && std::sqrt(vx * vx + vy * vy) > 0.95f * G(g_maxGround)) tutorials::Show("bhop");
        }
        if (s == kBallRoll && g_cfg.bhopRollJump) tutorials::Show("rolljump");
        if (!InAirState(s)) g_t.dashUsed = false;
        if (InAirState(s) && !InAirState(prev)) g_t.queued = false, g_prevWishValid = false;  // a new air phase
    }
    g_t.lastState = s;
    return entered;
}

// ------------------------------------------------------------------ movement formulas
// Quake 3 / CPMA (bg_pmove.c: PM_Friction, PM_Accelerate, PM_AirMove, CPM_PM_Aircontrol) and Source
// (gamemovement.cpp: AirAccelerate), unchanged except for units: Quake's 320 run speed is Harry's 22.
// They run in steps of at most 1/125 s (Quake's classic frame) so the result does not depend on the
// frame rate.
float Run() { return G(g_maxGround); }
float Q(float quakeUnits) { return quakeUnits * Run() / 320.0f; }  // Quake speed units -> Harry's

int Steps(float dt, float& step) {
    if (!(dt > 0.0f) || dt > 0.25f) dt = 1.0f / 60.0f;
    int n = static_cast<int>(std::ceil(dt * 125.0f - 1e-3f));
    if (n < 1) n = 1;
    if (n > 8) n = 8;
    step = dt / static_cast<float>(n);
    return n;
}

// PM_Friction (ground): control = max(speed, stopspeed); speed -= control * friction * dt
void Friction(float& vx, float& vy, float dt) {
    const float sp = std::sqrt(vx * vx + vy * vy);
    if (sp < 1e-4f) { vx = vy = 0; return; }
    const float stop = g_cfg.bhopStopSpeed * Run();
    const float control = sp < stop ? stop : sp;
    // momentum glide: above GlideSpeed (x run) the friction fades to GlideFriction over the next 15%, so
    // a fast Harry coasts on with no key held instead of stopping in a few steps
    float fr = g_cfg.bhopFriction;
    if (g_cfg.glideSpeed > 0.01f) {
        const float from = g_cfg.glideSpeed * Run(), t = (sp - from) / (0.15f * from);
        if (t > 0) fr *= 1.0f + (t > 1 ? 1 : t) * (g_cfg.glideFriction - 1.0f);
    }
    float ns = sp - control * fr * dt;
    if (ns < 0) ns = 0;
    vx *= ns / sp;
    vy *= ns / sp;
}

// PM_Accelerate: only the part of the velocity along the wish direction is limited (this is what
// makes strafing gain speed). `accelWish` is the wish speed the acceleration scales with: Quake
// passes the capped one, Source's AirAccelerate the uncapped one.
void Accelerate(float& vx, float& vy, float wx, float wy, float wishspeed, float accel, float accelWish, float dt) {
    const float add = wishspeed - (vx * wx + vy * wy);
    if (add <= 0) return;
    float acc = accel * dt * accelWish;
    if (acc > add) acc = add;
    vx += acc * wx;
    vy += acc * wy;
}

// CPM_PM_Aircontrol: holding only forward (or back), the velocity turns toward the wish direction
// without changing speed: k = 32 * aircontrol * dot^2 * dt (Quake units)
void AirControl(float& vx, float& vy, float wx, float wy, float dt) {
    const float sp = std::sqrt(vx * vx + vy * vy);
    if (sp < 1e-4f) return;
    float ux = vx / sp, uy = vy / sp;
    const float dot = ux * wx + uy * wy;
    if (dot > 0) {
        const float k = Q(32.0f) * g_cfg.bhopQAirControl * dot * dot * dt;
        ux = ux * sp + wx * k;
        uy = uy * sp + wy * k;
        const float n = std::sqrt(ux * ux + uy * uy);
        if (n > 1e-6f) ux /= n, uy /= n;
    }
    vx = ux * sp;
    vy = uy * sp;
}

float Clamp01(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }

void ClampTop(float& vx, float& vy) {
    const float n = std::sqrt(vx * vx + vy * vy), limit = TopSpeed();
    if (n > limit && n > 1e-4f) vx *= limit / n, vy *= limit / n;
}

// ------------------------------------------------------------------ air
// The air move (0x4CF440) eases each axis toward the wanted velocity +0x8EC (stick turned by the
// camera, times the state's air speed) with two calls to the easing function (0x4CF6B1 for X,
// 0x4CF700 for Y). Those two calls are redirected here: X computes the whole new velocity and keeps
// Y for the second call. Collision, gravity, landing and animation stay the game's.
// Air states that get the movement formulas: jumping, double jump, falling, the jump attack (49),
// the double jump attack (90) and the shield jump (104). Knockback (139) stays the game's.
bool AirModelState(int16_t s) {
    return s == kJumping || s == kDoubleJump || s == kFalling || s == 49 || s == 90 || s == 104;
}
bool GroundModelState(int16_t s) { return s == kWalkRun || s == 100; }

struct Stash {
    bool valid = false;
    uint32_t cur = 0;  // the Y "current" the second call will pass (checked bit for bit)
    float y = 0;
};
Stash g_airY, g_groundY;
bool g_inAirMove = false;
// SwitchState(state, 1) runs the new state's logic at once (RunStateLogic 0x4B1D20, counted by dev.cpp):
// a landing found by the air move or by jumping's own ground check runs the landing state's logic
// inside the old state's. Hopping from there starts a jump while the old state is still finishing,
// and the jump fails a frame later; the hop waits for the landing state's own frame instead.
bool Nested(void*) { return dev::StateDepth() > 1; }

void* Harry() { return *reinterpret_cast<void**>(0x917034); }
uint32_t Bits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

void AirVelocity(void* h, float tx, float ty, float vx, float vy, float ox, float oy, float& nx, float& ny) {
    const int16_t s = S16(h, 0x3DC);
    const float fwd = F(h, 0xB80), side = F(h, 0xB84);
    const float wish = std::sqrt(tx * tx + ty * ty);
    const float wx = wish > 1e-4f ? tx / wish : 0, wy = wish > 1e-4f ? ty / wish : 0;
    const float sp = std::sqrt(vx * vx + vy * vy);
    nx = vx, ny = vy;
    if (g_cfg.bhopAirStrafe) {
        float step;
        const int n = Steps(G(g_dt), step);
        const bool pureSide = std::fabs(side) > 0.1f && std::fabs(fwd) < 0.25f * std::fabs(side);
        const bool pureFwd = std::fabs(fwd) > 0.1f && std::fabs(side) < 0.25f * std::fabs(fwd);
        const float ang1 = std::atan2(wy, wx);
        float dAng = 0;
        if (g_prevWishValid && wish > 1e-3f) {
            dAng = ang1 - g_prevWishAng;
            while (dAng > 3.14159265f) dAng -= 6.2831853f;
            while (dAng < -3.14159265f) dAng += 6.2831853f;
            if (std::fabs(dAng) > 1.6f) dAng = 0;  // a new direction, not a turn
        }
        g_prevWishAng = ang1;
        g_prevWishValid = wish > 1e-3f;
        for (int i = 0; i < n && wish > 1e-3f; ++i) {
            const float a = ang1 - dAng * (1.0f - static_cast<float>(i + 1) / static_cast<float>(n));
            const float wx = std::cos(a), wy = std::sin(a);
            if (g_cfg.bhopAirModel == 0) {
                // Source AirAccelerate: wish speed capped at the air speed cap, acceleration scaled by
                // the uncapped wish speed
                const float capped = wish < g_cfg.bhopAirCap ? wish : g_cfg.bhopAirCap;
                Accelerate(nx, ny, wx, wy, capped, g_cfg.bhopAirAccel, wish, step);
            } else {
                // CPMA PM_AirMove
                float accel = (nx * wx + ny * wy) < 0 ? g_cfg.bhopQAirStop : g_cfg.bhopQAirAccel;
                float ws = wish;
                if (pureSide) {
                    if (ws > g_cfg.bhopAirCap) ws = g_cfg.bhopAirCap;
                    accel = g_cfg.bhopQStrafeAccel;
                }
                Accelerate(nx, ny, wx, wy, ws, accel, ws, step);
                if (pureFwd && g_cfg.bhopQAirControl > 0) AirControl(nx, ny, wx, wy, step);
            }
        }
        // Slower than a run (a standing or walking jump) the game's own air control fades in while
        // the stick is held, so ordinary platforming still reaches its ledges and can stop in the air;
        // from a run up it is the formulas alone. With the stick let go Harry keeps his velocity, like
        // Source (the game's own air move would brake him to a stop).
        if (g_cfg.bhopAirControl && wish > 1e-3f) {
            const float w = Clamp01((Run() - sp) / (0.35f * Run()));
            nx += (ox - nx) * w;
            ny += (oy - ny) * w;
        }
    } else if (sp > G(g_maxAir) * 1.01f) {
        // momentum only: no drag above the air speed; the velocity follows the wanted direction
        if (wish > 1e-3f && g_cfg.bhopAirTurn > 0) {
            const float a0 = std::atan2(ny, nx), a1 = std::atan2(ty, tx);
            float da = a1 - a0;
            while (da > 3.14159265f) da -= 6.2831853f;
            while (da < -3.14159265f) da += 6.2831853f;
            if (std::fabs(da) < 2.4f) {  // not when pulling back (that brakes)
                const float st = g_cfg.bhopAirTurn * G(g_dt);
                const float ang = a0 + (da > st ? st : (da < -st ? -st : da));
                nx = sp * std::cos(ang);
                ny = sp * std::sin(ang);
            }
        }
    } else {
        nx = ox, ny = oy;
    }
    ClampTop(nx, ny);
    if (g_cfg.debugInputLog) {
        static DWORD next = 0;
        if (GetTickCount() >= next) {
            next = GetTickCount() + 200;
            LOG("bhop: air st %d speed %.2f -> %.2f wish %.2f (fwd %.2f side %.2f) heading %.0f wish %.0f", s, sp, std::sqrt(nx * nx + ny * ny), wish,
                fwd, side, std::atan2(ny, nx) * 57.3f, std::atan2(ty, tx) * 57.3f);
        }
    }
}

float __cdecl AirEaseX(float target, float current, float rate, float eps) {
    g_airY.valid = false;
    void* h = Harry();
    if (!On() || !h || Bits(F(h, 0x8EC)) != Bits(target) || Bits(F(h, 0x330)) != Bits(current) || !AirModelState(S16(h, 0x3DC)))
        return Ease(target, current, rate, eps);
    const float ty = F(h, 0x8F0), vy = F(h, 0x334);
    const float ox = Ease(target, current, rate, eps), oy = Ease(ty, vy, rate, eps);
    float nx, ny;
    AirVelocity(h, target, ty, current, vy, ox, oy, nx, ny);
    g_airY = {true, Bits(vy), ny};
    return nx;
}
float __cdecl AirEaseY(float target, float current, float rate, float eps) {
    if (g_airY.valid && g_airY.cur == Bits(current)) {
        g_airY.valid = false;
        return g_airY.y;
    }
    return Ease(target, current, rate, eps);
}

// ------------------------------------------------------------------ ground
// DoMoveWalkRun (0x4D2260) eases v toward the wanted velocity +0x8EC (stick times the run speed of the
// moment: walk 7, run 22, Super Run 50, shield 14, slopes) at 4/s, 8-20/s when the stick is let go
// (calls at 0x4D2EF7 / 0x4D2F4D). With QuakeGround it is Quake's PM_WalkMove instead: friction, then
// PM_Accelerate toward the same wanted velocity. The hop happens before the move on the frame it is
// pressed (WalkRun_Hook), so a jump on the landing frame skips the friction like Quake's jump does.
// Slippery ground (+0x16A0) keeps the game's own sliding.
float __cdecl GroundEaseX(float target, float current, float rate, float eps) {
    g_groundY.valid = false;
    void* h = Harry();
    if (!On() || !g_cfg.bhopGroundModel || !h || Bits(F(h, 0x8EC)) != Bits(target) || Bits(F(h, 0x330)) != Bits(current) ||
        !GroundModelState(S16(h, 0x3DC)) || *reinterpret_cast<uint8_t*>(static_cast<char*>(h) + 0x16A0))
        return Ease(target, current, rate, eps);
    const float ty = F(h, 0x8F0);
    float vx = current, vy = F(h, 0x334);
    const uint32_t cy = Bits(vy);
    if (g_inAirMove || Nested(h)) {
        // walkrun's first frame run by the landing itself (SwitchState runs the new state's logic at
        // once): this is still the landing frame, no friction yet (the hop comes on the next frame)
        g_groundY = {true, cy, vy};
        return vx;
    }
    const float wish = std::sqrt(target * target + ty * ty);
    const float wx = wish > 1e-4f ? target / wish : 0, wy = wish > 1e-4f ? ty / wish : 0;
    float step;
    const int n = Steps(G(g_dt), step);
    for (int i = 0; i < n; ++i) {
        Friction(vx, vy, step);
        if (wish > 1e-4f) Accelerate(vx, vy, wx, wy, wish, g_cfg.bhopGroundAccel, wish, step);
    }
    ClampTop(vx, vy);
    if (g_cfg.debugInputLog) {
        static DWORD next = 0;
        if (GetTickCount() >= next) {
            next = GetTickCount() + 200;
            LOG("bhop: ground st %d speed %.2f -> %.2f wish %.2f", S16(h, 0x3DC), std::sqrt(current * current + F(h, 0x334) * F(h, 0x334)),
                std::sqrt(vx * vx + vy * vy), wish);
        }
    }
    g_groundY = {true, cy, vy};
    return vx;
}
float __cdecl GroundEaseY(float target, float current, float rate, float eps) {
    if (g_groundY.valid && g_groundY.cur == Bits(current)) {
        g_groundY.valid = false;
        return g_groundY.y;
    }
    return Ease(target, current, rate, eps);
}

// Wish direction from the stick and camera (what the air and ground moves aim for), unit length.
bool WishDir(void* h, float& dx, float& dy) {
    const float s0 = F(h, 0xB80), s1 = F(h, 0xB84);
    dx = s1 * F(h, 0x440) - s0 * F(h, 0x44C);
    dy = s1 * F(h, 0x444) - s0 * F(h, 0x450);
    const float n = std::sqrt(dx * dx + dy * dy);
    if (n < 0.2f) return false;
    dx /= n, dy /= n;
    return true;
}

void __fastcall Air_Hook(void* h) {
    const int16_t s = S16(h, 0x3DC);
    if (!On() || !AirModelState(s)) {
        oAir(h);
        return;
    }
    TrackFrame(h);  // the attack and shield air states have no hook of their own
    const float maxA = G(g_maxAir);
    // tips: the Super Run (heroic slot +0x191C owned) can dash in the air; strafing at speed
    if (g_cfg.bhopAirDash && *reinterpret_cast<uint8_t*>(static_cast<char*>(h) + 0x191C)) tutorials::Show("airdash");
    else if (g_cfg.bhopAirStrafe && F(h, 0x344) > maxA * 1.05f) tutorials::Show("strafe");
    // air dash: the Super Run button (+0xBE4, only set when the upgrade is owned), pressed in the air
    {
        const bool down = *reinterpret_cast<int32_t*>(static_cast<char*>(h) + 0xBE4) != 0;
        if (down && !g_t.dashWasDown && g_cfg.bhopAirDash && !g_t.dashUsed) {
            float vx = F(h, 0x330), vy = F(h, 0x334);
            const float sp = std::sqrt(vx * vx + vy * vy);
            float dx, dy, n = 1.0f;
            if (!WishDir(h, dx, dy)) {
                dx = vx, dy = vy, n = sp;                                                        // no stick: keep going
                if (n < 1e-3f) dx = -F(h, 0x850), dy = -F(h, 0x854), n = std::sqrt(dx * dx + dy * dy);  // standing: facing
            }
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
    g_t.airborne = true;
    g_t.landV[0] = F(h, 0x330);
    g_t.landV[1] = F(h, 0x334);
    // The air move switches to the landing state itself, and the switch runs the new state's logic
    // at once, inside this call: a hop from there would start while MoveInAir is still finishing its
    // landing. TryHop waits for the landing state's own next frame instead (no friction is lost: the
    // first landing frame and walkrun before its move both hop first).
    g_inAirMove = true;
    oAir(h);  // the velocity itself: AirEaseX / AirEaseY
    g_inAirMove = false;
}

// ------------------------------------------------------------------ states
// The jump state for the ground Harry is on: jumpintro (26), or shieldjump (103) with the shield
// (0x4CC660, the game's own choice).
int JumpState(void* h) {
    using Fn = int16_t(__thiscall*)(void*);
    return reinterpret_cast<Fn>(0x4CC660)(h);
}

// Jump again after landing. Quake's rules: the speed is whatever the ground left (nothing on the
// landing frame itself, see GroundEaseX), the press may come early (a press in the air that was not
// a double jump is queued, like the reference's JumpQueue; JumpBuffer covers presses just before
// landing) or be held (HoldToHop, at run speed or faster). HopBoost (default 0) and its combos are
// optional extras on top.
bool TryHop(void* h) {
    if (g_inAirMove || Nested(h)) {
        if (g_cfg.debugInputLog) LOG("bhop: landing inside the air move (state %d): hop next frame", S16(h, 0x3DC));
        return false;
    }
    const double now = Now();
    if (g_t.landedAt <= 0) return false;
    // past the window (and at least two frames, for low frame rates), or Harry did something else on
    // the ground in between (an attack, a crouch: no hop checks ran for a while)
    if ((now - g_t.landedAt > g_cfg.bhopWindow && g_t.groundFrames >= 2) || now - g_t.landedAt > g_cfg.bhopWindow + 0.4) {
        g_t.landedAt = -1;
        g_t.chain = 0;
        g_t.queued = false;
        return false;
    }
    ++g_t.groundFrames;
    float vx = F(h, 0x330), vy = F(h, 0x334);
    float sp = std::sqrt(vx * vx + vy * vy);
    const bool buffered = g_t.queued || (g_t.jumpPressedAt > 0 && g_t.jumpPressedAt >= g_t.landedAt - g_cfg.bhopJumpBuffer &&
                                         now - g_t.jumpPressedAt < g_cfg.bhopJumpBuffer + g_cfg.bhopWindow);
    const bool held = g_cfg.bhopAutoHop && JumpDown() && (sp >= 0.95f * Run() || g_t.chain > 0);
    if (!buffered && !held) {
        if (g_cfg.debugInputLog && g_t.groundFrames == 1)
            LOG("bhop: no hop yet in %d (%.0f ms after landing, speed %.2f, jump %d, chain %d)", S16(h, 0x3DC), (now - g_t.landedAt) * 1000.0,
                sp, JumpDown() ? 1 : 0, g_t.chain);
        return false;
    }
    const double landed = g_t.landedAt;
    g_t.landedAt = -1;
    g_t.jumpPressedAt = -1;
    g_t.queued = false;
    const float limit = TopSpeed();
    if (sp > 0.8f * Run() && g_t.airborne) {
        g_t.airborne = false;
        ++g_t.chain;
        // optional: a boost per hop, more right after a double jump, roll-jump or air dash
        float boost = g_cfg.bhopHopBoost;
        if (g_t.usedDouble) boost *= g_cfg.bhopDoubleBoost;
        if (g_t.fromRoll) boost *= g_cfg.bhopRollBoost;
        if (g_t.fromDash) boost *= g_cfg.bhopRollBoost;
        g_t.comboShown = boost;
        if (boost > 0 && sp > 1e-3f) {
            // HopBoostMode 1 (default, Half-Life 2's jump boost): a fixed amount of the run speed per
            // hop, so it keeps adding at any speed; 0: a fraction of the current speed
            float ns = g_cfg.bhopHopBoostMode == 1 ? sp + boost * Run() : sp * (1.0f + boost);
            if (ns > limit) ns = limit;
            vx *= ns / sp;
            vy *= ns / sp;
            sp = ns;
            F(h, 0x330) = vx;
            F(h, 0x334) = vy;
        }
        F(h, 0x344) = sp;
    }
    if (g_cfg.debugInputLog)
        LOG("bhop: hop %d at %.2f (%.0f ms after landing, %s, boost %.2f)", g_t.chain, sp,
            (now - landed) * 1000.0, held && !buffered ? "held" : "pressed", g_t.comboShown);
    g_t.usedDouble = false;
    g_t.fromDash = false;
    g_t.fromRoll = g_t.pendingFromRoll;  // the hop after a roll-jump gets the roll combo
    g_t.pendingFromRoll = false;
    g_t.hopIntro = true;
    SwitchState(h, JumpState(h));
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
                g_t.groundFrames = 0;
            }
        }
        if (TryHop(h)) return;
    }
    oWalkRun(h);
}

void IntroDone(void* h, bool first, int16_t state) {
    // the crouch before a jump stands Harry still; with speed, make it short
    if (On() && first && S16(h, 0x3DC) == state) {
        if (g_t.hopIntro && g_cfg.bhopInstantHop)
            F(h, 0x3D4) = 0.0f;  // hop: no crouch, jump on the next frame
        else if (F(h, 0x344) > G(g_maxGround) * 1.05f)
            F(h, 0x3D4) *= 0.35f;
        if (g_cfg.debugInputLog) LOG("bhop: jump crouch %d: %.3f s (speed %.2f, hop %d)", state, F(h, 0x3D4), F(h, 0x344), g_t.hopIntro ? 1 : 0);
        g_t.hopIntro = false;
    }
}
// [Movement] HeroicHold: the heroic dive (superjumpout 28) is Jump with the heroic button held, or
// Jump while super-running (0x4B27BE: +0xBB4 with +0xBE4 or +0x704, and the heroic +0x1924 owned).
// Holding Jump from a standing / running jump for HeroicHold seconds turns that jump into it; a tap
// stays a plain jump. Hops (Jump still held from the air) never count.
// sprinting: the Super Run (its button +0xBE4 held, which the game sets only with the upgrade) at
// above the plain run's top speed
bool Sprinting(void* h) {
    return *reinterpret_cast<int32_t*>(static_cast<char*>(h) + 0xBE4) != 0 && F(h, 0x344) > G(g_maxGround) * 1.02f;
}
double g_heroicPressAt = -1;
bool g_ownDive = false;  // the dive asked for by holding Jump (FilterSwitch lets it through)
// 0.48: the hold is decided in the jump's crouch (the intro, still on the ground): while Jump is held
// the crouch waits (its length, +0x3D4, pushed out), and the dive starts from it when the hold time is
// up; letting go jumps at once. Up to 0.47 the plain jump started and the dive came out of it in the
// air: Harry hopped, then dived.
float g_introLen = -1;  // the crouch's own length while it waits
bool HeroicOwned(void* h) { return *reinterpret_cast<uint32_t*>(static_cast<char*>(h) + 0x1924) != 0; }
void Dive(void* h) {
    if (g_cfg.debugInputLog) LOG("bhop: heroic dive (ours: the dive key or a held Jump)");
    g_ownDive = true;
    SwitchState(h, 28);
    g_ownDive = false;
}
// the crouch's frames: true when the dive was started (the crouch's own logic is skipped)
bool HeroicIntroFrame(void* h, bool first) {
    if (first) {
        g_introLen = -1;
        g_heroicPressAt = (g_cfg.heroicHold > 0.0f && !g_t.hopIntro && JumpDown() && HeroicOwned(h) && Sprinting(h)) ? Now() : -1;
        return false;
    }
    if (g_heroicPressAt < 0) return false;
    if (!JumpDown()) {  // a tap: the jump goes now
        if (g_introLen >= 0) F(h, 0x3D4) = g_introLen;
        g_introLen = -1;
        g_heroicPressAt = -1;
        return false;
    }
    if (Now() - g_heroicPressAt >= g_cfg.heroicHold) {
        g_heroicPressAt = -1;
        g_introLen = -1;
        Dive(h);
        return true;
    }
    return false;
}
// after the crouch's frame: keep it waiting while the hold is undecided
void HeroicIntroHold(void* h) {
    if (g_heroicPressAt < 0 || S16(h, 0x3DC) != kJumpIntro) return;
    if (g_introLen < 0) g_introLen = F(h, 0x3D4);
    F(h, 0x3D4) = 1e6f;
}
// from the air (a jump whose crouch was skipped): the old way, the jump turns into the dive
void HeroicHoldTick(void* h) {
    if (g_cfg.heroicHold <= 0.0f || g_heroicPressAt < 0) return;
    if (!JumpDown() || F(h, 0x3D0) > 0.6f) {
        g_heroicPressAt = -1;
        return;
    }
    if (Now() - g_heroicPressAt < g_cfg.heroicHold) return;
    g_heroicPressAt = -1;
    if (!HeroicOwned(h)) return;
    Dive(h);
}

void __fastcall JumpIntro_Hook(void* h) {
    const bool first = TrackFrame(h);
    const bool hop = g_t.hopIntro;
    if (HeroicIntroFrame(h, first)) return;
    oJumpIntro(h);
    if (first) {
        const bool keep = g_t.hopIntro;
        g_t.hopIntro = hop;
        if (g_heroicPressAt >= 0 && hop) g_heroicPressAt = -1;
        g_t.hopIntro = keep;
    }
    IntroDone(h, first, kJumpIntro);
    HeroicIntroHold(h);
}
// the shield's jump (103: JumpSetup, then shieldjumploop 104 when its length is up)
Fn_t oShieldJump = nullptr;
void __fastcall ShieldJump_Hook(void* h) {
    const bool first = TrackFrame(h);
    oShieldJump(h);
    IntroDone(h, first, 103);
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
        pressed = 0;  // no double jump: queue the hop for the landing
        g_t.jumpPressedAt = Now();
        g_t.queued = true;
    }
}

void __fastcall Jumping_Hook(void* h) {
    const bool first = TrackFrame(h);
    if (first) g_t.usedDouble = false;
    if (!first) AirPress(h, true);
    SpeedJump(h, oJumping, first);
    if (S16(h, 0x3DC) == kJumping) HeroicHoldTick(h);
}
void __fastcall DoubleJump_Hook(void* h) {
    const bool first = TrackFrame(h);
    if (first) {
        g_t.usedDouble = true;
        // DoubleJumpRedirect: the double jump turns the whole horizontal speed toward the direction
        // held (camera-relative), so it doubles as a sharp turn mid-hop without losing speed
        float dx, dy;
        const float vx = F(h, 0x330), vy = F(h, 0x334), sp = std::sqrt(vx * vx + vy * vy);
        if (On() && g_cfg.bhopDoubleRedirect && sp > 0.5f * Run() && WishDir(h, dx, dy)) {
            F(h, 0x330) = dx * sp;
            F(h, 0x334) = dy * sp;
            if (g_cfg.debugInputLog) LOG("bhop: double jump turns %.0f deg at %.1f", std::acos(std::max(-1.0f, std::min(1.0f, (vx * dx + vy * dy) / sp))) * 57.3f, sp);
        }
    } else {
        AirPress(h, false);
    }
    SpeedJump(h, oDoubleJump, first);
}
void __fastcall Falling_Hook(void* h) {
    TrackFrame(h);
    oFalling(h);
}
// Moving faster than a walk on the ground (coasting keeps walkrun instead of idle).
bool Coasting(void* h) {
    const float vx = F(h, 0x330), vy = F(h, 0x334);
    return g_cfg.bhopGroundModel && std::sqrt(vx * vx + vy * vy) > 0.35f * Run();
}

// Landing states (10 landing, 91 double jump attack landing, 105 shield jump landing): a hop is
// possible from the first frame on; after it the ground's friction applies (the landing animations
// leave v alone, so without it a late hop would keep everything).
void LandingFrame(void* h, Fn_t orig, int16_t state) {
    const bool first = TrackFrame(h);
    if (On() && S16(h, 0x3DC) == state) {
        if (TryHop(h)) return;
        // Landing with the stick let go: the game plays the landing out on the spot and goes idle,
        // which stops Harry dead. Moving faster than a walk, he coasts in walkrun instead and the
        // ground's friction slows him (Source / Quake: momentum is lost only to friction).
        float dx, dy;
        if (Coasting(h) && !WishDir(h, dx, dy) && !g_inAirMove && !Nested(h)) {
            using Walk_t = int16_t(__thiscall*)(void*);
            const int16_t walk = reinterpret_cast<Walk_t>(0x4CC640)(h);  // walkrun, or shield walk
            if (g_cfg.debugInputLog) LOG("bhop: landed without the stick at %.2f: coasting in %d", F(h, 0x344), walk);
            SwitchState(h, walk);
            return;
        }
        if (!first && g_cfg.bhopGroundModel) {
            float vx = F(h, 0x330), vy = F(h, 0x334), step;
            const int n = Steps(G(g_dt), step);
            for (int i = 0; i < n; ++i) Friction(vx, vy, step);
            F(h, 0x330) = vx, F(h, 0x334) = vy;
        }
    }
    orig(h);
}
Fn_t oDubLand = nullptr, oShieldLand = nullptr;
void __fastcall Landing_Hook(void* h) { LandingFrame(h, oLanding, kLanding); }
void __fastcall DubLand_Hook(void* h) { LandingFrame(h, oDubLand, 91); }
void __fastcall ShieldLand_Hook(void* h) { LandingFrame(h, oShieldLand, 105); }
// shield walk (100) uses the same ground move as walkrun; hops from it too
Fn_t oShieldWalk = nullptr;
void __fastcall ShieldWalk_Hook(void* h) {
    TrackFrame(h);
    if (On() && S16(h, 0x3DC) == 100 && TryHop(h)) return;
    oShieldWalk(h);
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
    auto at = [](int st) { return *reinterpret_cast<uint32_t*>(kStateTable + st * 0x30 + 0x10); };
    if (at(91) && at(100) && at(103) == 0x4E7E00 && at(105) == 0x4E81C0) {
        n += HookState(91, DubLand_Hook, &oDubLand);
        n += HookState(100, ShieldWalk_Hook, &oShieldWalk);
        n += HookState(103, ShieldJump_Hook, &oShieldJump);
        n += HookState(105, ShieldLand_Hook, &oShieldLand);
    }
    // the velocity formulas: the easing calls of the air move and of DoMoveWalkRun
    auto redirect = [](uintptr_t site, const void* to) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(site);
        const uintptr_t target = site + 5 + *reinterpret_cast<const int32_t*>(p + 1);
        return p[0] == 0xE8 && target == 0x650240 && patch::RedirectCall(site, to);
    };
    const int calls = redirect(0x4CF6B1, reinterpret_cast<const void*>(&AirEaseX)) + redirect(0x4CF700, reinterpret_cast<const void*>(&AirEaseY)) +
                      redirect(0x4D2EF7, reinterpret_cast<const void*>(&GroundEaseX)) + redirect(0x4D2F4D, reinterpret_cast<const void*>(&GroundEaseY));
    LOG("bhop: air move %s, %d/11 states hooked, %d/4 velocity calls (%s; air %s, ground %s)", oAir ? "hooked" : "NOT hooked", n, calls,
        g_cfg.bhop ? "on" : "off", g_cfg.bhopAirModel == 0 ? "Source" : "Quake/CPMA", g_cfg.bhopGroundModel ? "Quake" : "game's");
    if (*reinterpret_cast<uint32_t*>(kStateTable + 57 * 0x30 + 0x10) == 0x4DA780 && HookState(57, VineSwing_Hook, &oVineSwing))
        LOG("bhop: vine climbing button hooked (button bit %02X)", static_cast<unsigned>(g_cfg.vineClimbButton));
    if (at(73) == 0x4DD630 && at(97) == 0x4DDE60 && at(98) == 0x4DE210) {
        int r = HookState(73, VineClimb_Hook, &oVineClimb) + HookState(97, VineToIdle_Hook, &oVineToIdle) + HookState(98, VineIdle_Hook, &oVineIdle);
        LOG("bhop: rope keys %s (%d/3 vine states)", g_cfg.ropeKeys ? "on" : "off", r);
    }
    if (at(54) == 0x4D7E30 && HookState(54, Swim_Hook, &oSwim))
        LOG("bhop: water momentum %s (glide %.1f s)", g_cfg.waterMomentum ? "on" : "off", g_cfg.waterGlide);
}

int Chain() { return g_t.chain; }

// dev.cpp's SwitchState hook asks before every switch of Harry's state: -1 refuses it. Walkrun (or
// shield walk) going idle while Harry still coasts faster than a walk with the stick let go is
// refused, so friction, not the idle state, stops him.
int FilterSwitch(void* h, int from, int to) {
    // The heroic dive only while sprinting (0.48.1): the game dives on Jump whenever the heroic
    // button is held (0x4B27BE), and on the modern keys that button is Run, so every running jump
    // dived. Not sprinting (the Super Run's speed), it is a plain jump; the dive key (HeroicDiveKey)
    // and HeroicHold dive on purpose (g_ownDive).
    if (to == 28 && !g_ownDive && !Sprinting(h)) {
        if (from == kJumpIntro || from == kJumping || from == kDoubleJump || from == kFalling) return -1;
        if (g_cfg.debugInputLog) LOG("bhop: the game's heroic dive from state %d at speed %.1f: not sprinting, a plain jump", from, F(h, 0x344));
        return kJumpIntro;
    }
    if (!On() || to != 0 || (from != kWalkRun && from != 100)) return to;
    float dx, dy;
    if (WishDir(h, dx, dy) || !Coasting(h)) return to;
    return -1;
}

// [Controls] HeroicDiveKey: the heroic dive on one key, without sprinting (game thread, every frame
// with Harry). From the ground (idle, walking / running, landing, the quick turn), with the heroic owned.
void DiveKeyTick(void* h) {
    static bool was = false;
    const bool down = g_cfg.heroicDiveKey && input::RawDown(g_cfg.heroicDiveKey);
    const bool press = down && !was;
    was = down;
    if (!press || !h) return;
    const int16_t st = S16(h, 0x3DC);
    if (!(st <= 8 || st == 10 || st == 12) || !HeroicOwned(h)) return;
    if (g_cfg.debugInputLog) LOG("bhop: dive key: heroic dive from state %d", st);
    Dive(h);
}

}  // namespace bhop
