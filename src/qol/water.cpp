// Hi-res water: fix what it breaks, and a better water shader.
//
// The PC port added "Enable hi-res water" (shader model 3): a GPU wave simulation (HLSL at
// 0x8FD118) and a vertex-texture-fetch water surface (assembly at 0x8FE3D8, pixel shaders at
// 0x8FF0A8 / 0x8FF2D8, assembled at load by 0x680F08..). Turning it on sets 0x91768E, and then
// for every wave patch (EIWavePatch) the original CPU water is skipped:
//   * EIWavePatch::Update (vf11, 0x66CC30) deletes every ripple the moment it is created, so
//     ripples that move or that their creator keeps steering (by the id AddRipple returns) are gone;
//   * the same function stops advancing the texture scroll (+0x1B4/+0x1B8 by speed +0x1AC/+0x1B0),
//     so flowing water (currents) stands still;
//   * AddRipple (0x66C920) only drops a one-off splash into the GPU simulation, ignoring the
//     ripple's velocity and lifetime.
// That is what breaks the special water effects. Each patch has a "classic water" switch at
// +0x2B0 +0x1FA (getter 0x680A60, setter 0x680AA0) which the game itself uses for quicksand and the
// well. Up to 0.29 ptlefix flipped it for every patch with a flowing texture: currents kept moving
// but lost the hi-res surface and its reflection.
//
// 0.30: flowing water stays hi-res. The water texture's coordinates in the hi-res surface come
// straight from the mesh (vs_3_0 at 0x8FE3D8: o2.zw = v3.zw), so the scroll the classic path adds
// (+0x18C = -size/2 + scroll) is added in the vertex shader instead: o2.zw = v3.zw + c66.xy. The
// scroll advances here as the game's own code does it (+0x1B4 += speed / 60, wrapped to 0..1), and
// at each draw of the water shader c66 gets the scroll of the patch being drawn, recognised by the
// wave simulation texture bound to the vertex sampler (each patch has its own).
//
// The shader: the original pixel shaders mix the reflection, the water texture and a Fresnel term
// (R0 in c22) but have no highlight. The improved ones add a sun glint (Blinn-Phong on the
// simulated normal, world space, Z up) and Schlick's exponent 5 for the Fresnel term.
//
// 0.17: the glint was a bright streak across some water (a fixed sun direction, also in caves): it
// is now tighter, scaled by how bright the reflection is there, and its strength is a setting.
//
// [Game] HiResWater=1, [Graphics] WaterFix=1, WaterShader=1, WaterGlint=0.2 (0 = no glint)
#include <windows.h>
#include <d3d9.h>

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/verbose.h"
#include "ssao_shaders_bin.h"

namespace headlook { double Limbs(float (*out)[3]); }
namespace textures { uint32_t HashOf(const void* tex); }
namespace ssao {
bool IsReflectionSurface(void* s);
void ReflectionDrawn(void* s, unsigned long pixels, bool havePixels, unsigned frame);
unsigned FrameNo();
IDirect3DTexture9* SceneDepth(IDirect3DDevice9* d, bool zwriteOff, float* size, bool copyOnly = false, bool again = false);
bool MainCamera(float* pos, float* fwd);
bool IsBackBufferTarget(IDirect3DDevice9* d);
bool DepthIsBuffer();
}  // namespace ssao
namespace water { void ReleaseQueries(); }

namespace water {
namespace {

constexpr uintptr_t kHiResFlag = 0x91768E;   // set by the shader cache when hi-res water is in use
constexpr uintptr_t kUpdate = 0x66CC30;      // EIWavePatch::vf11 (update)
constexpr uintptr_t kAddRipple = 0x66C920;   // EIWavePatch::AddRipple(pos2*, vel2*, amp, life) -> id
constexpr uintptr_t kForceClassic = 0x680AA0;
constexpr int kHiRes = 0x2B0, kClassicByte = 0x1FA, kScrollSpeed = 0x1AC;

using Update_t = void(__thiscall*)(void*);
using AddRipple_t = uint32_t(__thiscall*)(void*, const float*, const float*, float, float);
using ForceClassic_t = void(__thiscall*)(void*);
Update_t oUpdate;
AddRipple_t oAddRipple;
const auto ForceClassic = reinterpret_cast<ForceClassic_t>(kForceClassic);

bool HiResOn() { return *reinterpret_cast<volatile uint8_t*>(kHiResFlag) != 0; }
bool Classic(void* patch) { return *(static_cast<uint8_t*>(patch) + kHiRes + kClassicByte) != 0; }

void MakeClassic(void* patch, const char* why) {
    ForceClassic(static_cast<uint8_t*>(patch) + kHiRes);
    static int n = 0;
    if (n++ < 40) LOG("water: patch %p uses %s: classic water for it (hi-res elsewhere)", patch, why);
}

// Ripples on hi-res water. The classic water keeps a list of ripples (0x44 bytes: +4 life, +8 amp,
// +0x14/+0x18 position, +0x1C/+0x20 velocity, +0x24 age, +0x38 id). Hi-res water drops a splash into
// its simulation and deletes the ripple at once. 0.24.1 redrew ripples created with a velocity as a
// trail of splashes, but the raft's bow wave and the eels create a still ripple and then steer it by
// its id every frame (GetRipple 0x66C8D0: position set to theirs, age reset to keep it alive): with
// the ripple gone, GetRipple returned nothing and they had no water effect at all (0.31 report).
// Now every ripple made on hi-res water gets a stand-in kept here: GetRipple hands it out when the
// game's list no longer has the id, its velocity moves it, and while it moves (or is kept alive) a
// splash is dropped along its path.
struct Shadow {
    uint8_t r[0x44];   // the ripple as its creator sees it
    void* patch;
    uint32_t id;
    float amp;         // AddRipple's amplitude
    float lastPos[2];  // where the last splash went
    double last, lastEmit, touched;
};
std::vector<Shadow*> g_shadows;
uint32_t AddRipple_Test(void* patch, const float* pos, const float* vel);
void* GetRipple_Test(void* patch, uint32_t id);
volatile LONG g_shadowLookups = 0;
float& RF(Shadow* sh, int o) { return *reinterpret_cast<float*>(sh->r + o); }
double Seconds() {
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

// ---- flowing water on the hi-res surface (see the top)
struct Flow {
    void* patch;
    volatile float scroll[2];
    volatile DWORD seen;        // GetTickCount of its last update
    void* tex;                  // the wave texture the render thread found for it (0: not yet)
    DWORD since;                // registered at
};
Flow g_flow[32];
volatile LONG g_flowCount = 0;
bool g_flowShader = false;      // the water vertex shader takes the scroll (c66)
IDirect3DVertexShader9* volatile g_waterVS = nullptr;
volatile bool g_anyMatch = false;   // a flowing patch's draw has been recognised this session
volatile LONG g_waterDraws = 0;     // draws with the hi-res water shader

Flow* FlowOf(void* patch, bool add) {
    const LONG n = g_flowCount;
    for (LONG i = 0; i < n; ++i)
        if (g_flow[i].patch == patch) return &g_flow[i];
    if (!add) return nullptr;
    // a free slot: an unused one, or one not updated for 3 s (its level is gone)
    for (LONG i = 0; i < n; ++i)
        if (GetTickCount() - g_flow[i].seen > 3000) {
            g_flow[i].tex = nullptr, g_flow[i].scroll[0] = g_flow[i].scroll[1] = 0, g_flow[i].patch = patch;
            g_flow[i].since = g_flow[i].seen = GetTickCount();
            LOG("water: patch %p has flowing water: kept hi-res, its texture scrolls in the shader", patch);
            return &g_flow[i];
        }
    if (n >= 32) return nullptr;
    LOG("water: patch %p has flowing water: kept hi-res, its texture scrolls in the shader", patch);
    g_flow[n].patch = patch;
    g_flow[n].tex = nullptr;
    g_flow[n].since = g_flow[n].seen = GetTickCount();
    InterlockedIncrement(&g_flowCount);
    return &g_flow[n];
}

// ---- water probe (F1 > Gameplay > Testing "Probe the water", [Debug] WaterProbe=1): 4 seconds of
// what the water does, into ptlefix.log (waterprobe). Every wave patch (hi-res or classic, flowing,
// its simulation grid, the splashes queued for it, the ripples in its list), every AddRipple and
// GetRipple by who called it (the raft, the eels, Harry: their code addresses) and whether the
// ripple was found in the game's list, in a stand-in or not at all, the stand-ins' splashes; and
// from the render thread, the water's draws of one frame (shaders, render target, every texture
// with its size and format) with the textures written next to the log as
// ptlefix_probe_water_<n>.bmp (float textures scaled to their range, NaN magenta, Inf yellow).
volatile LONG g_wpArm = 0;           // asked for
volatile double g_wpUntil = 0;       // recording until (Seconds)
volatile LONG g_wpRender = 0;        // the render thread records draws (draw budget left)
volatile LONG g_wpDumps = 0;
struct WpCaller {
    void* at;
    int add, getList, getShadow, getMiss;
};
WpCaller g_wpCallers[32];
int g_wpCallerN = 0;
int g_wpSplashes = 0, g_wpUpdates = 0;
CRITICAL_SECTION g_wpLock;
bool g_wpLockInit = false;
WpCaller* WpCallerOf(void* at) {
    for (int i = 0; i < g_wpCallerN; ++i)
        if (g_wpCallers[i].at == at) return &g_wpCallers[i];
    if (g_wpCallerN >= 32) return nullptr;
    g_wpCallers[g_wpCallerN] = {at, 0, 0, 0, 0};
    return &g_wpCallers[g_wpCallerN++];
}
bool WpOn() { return g_wpUntil > 0 && Seconds() < g_wpUntil; }
int I32(const void* p, int o) { return *reinterpret_cast<const int*>(static_cast<const uint8_t*>(p) + o); }
float F32(const void* p, int o) { return *reinterpret_cast<const float*>(static_cast<const uint8_t*>(p) + o); }
void WpPatch(void* p, const char* when) {
    if (!p || IsBadReadPtr(p, 0x2C0)) return;
    const float* sp = reinterpret_cast<const float*>(static_cast<uint8_t*>(p) + kScrollSpeed);
    int n = 0;
    for (const uint8_t* r = *reinterpret_cast<uint8_t* const*>(static_cast<uint8_t*>(p) + 0x11C); r && n < 1000 && !IsBadReadPtr(r, 0x44);
         r = *reinterpret_cast<uint8_t* const*>(r + 0x3C))
        ++n;
    int shadows = 0;
    for (Shadow* sh : g_shadows) shadows += sh->patch == p;
    const uint8_t* h = static_cast<uint8_t*>(p) + kHiRes;  // the hi-res part (EIWavePatch +0x2B0, 0x6810E0's this)
    LOG("waterprobe: %s patch %p %s, %s, at %.1f %.1f %.1f, %.0f x %.0f units, grid %dx%d, cell scale %.3f %.3f, "
        "scroll %.3f %.3f (speed %.3f %.3f), splashes queued %d, ripples listed %d (count %d), stand-ins %d, next id %d",
        when, p, Classic(p) ? "CLASSIC" : "hi-res", sp[0] != 0 || sp[1] != 0 ? "flowing" : "still", F32(h, 0x1C4), F32(h, 0x1C8), F32(h, 0x1CC),
        F32(h, 0x1DC), F32(h, 0x1E0), I32(h, 0x150), I32(h, 0x154), F32(h, 0x1E4), F32(h, 0x1E8), F32(p, 0x1B4), F32(p, 0x1B8), sp[0], sp[1],
        I32(h, 0x208), n, I32(p, 0x238), shadows, I32(p, 0x2AC));
}
void WpArm() {
    if (!g_wpLockInit) InitializeCriticalSection(&g_wpLock), g_wpLockInit = true;
    EnterCriticalSection(&g_wpLock);
    g_wpCallerN = 0;
    g_wpSplashes = g_wpUpdates = 0;
    LeaveCriticalSection(&g_wpLock);
    LOG("waterprobe: start: hi-res water %s, fix %d, shader %d, flow shader %d, detail %d, reflection %d, %d stand-ins, %ld water draws so far, "
        "flowing patches %ld, a flowing draw recognised %d",
        HiResOn() ? "on" : "OFF", g_cfg.waterFix ? 1 : 0, g_cfg.waterShader ? 1 : 0, g_flowShader ? 1 : 0, g_cfg.waterDetail, g_cfg.waterReflectionSize,
        static_cast<int>(g_shadows.size()), static_cast<long>(g_waterDraws), static_cast<long>(g_flowCount), g_anyMatch ? 1 : 0);
    for (int k = 0; k < 16; ++k) {  // the hi-res patches' table (0x9233A8)
        const uintptr_t wp = reinterpret_cast<const volatile uintptr_t*>(0x9233A8)[k];
        if (wp >= 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(wp), 0x2C0)) LOG("waterprobe: hi-res table %d: %p", k, reinterpret_cast<void*>(wp));
    }
    g_wpUntil = Seconds() + 4.0;
    InterlockedExchange(&g_wpDumps, 0);
    InterlockedExchange(&g_wpRender, 400);
}
void WpEnd() {
    EnterCriticalSection(&g_wpLock);
    LOG("waterprobe: 4 s: %d patch updates, %d stand-in splashes, %d stand-ins now; ripple calls by caller:", g_wpUpdates, g_wpSplashes,
        static_cast<int>(g_shadows.size()));
    for (int i = 0; i < g_wpCallerN; ++i) {
        const WpCaller& c = g_wpCallers[i];
        LOG("waterprobe:   from %p: AddRipple %d, GetRipple found in the list %d, in a stand-in %d, NOT FOUND %d", c.at, c.add, c.getList, c.getShadow,
            c.getMiss);
    }
    if (!g_wpCallerN) LOG("waterprobe:   (no AddRipple / GetRipple calls)");
    LeaveCriticalSection(&g_wpLock);
    LOG("waterprobe: end");
}

struct TestReq {
    float x, y, vx, vy;
    int n;
    volatile LONG pending;
} g_testReq = {};
std::vector<std::pair<void*, uint32_t>> g_testSteer;  // test ripples kept alive (GetRipple each update, as the eels do)
double g_testUntil = 0;

// the level's water patches as they are set up (for the underwater look: postfx.cpp asks whether the
// camera is below a surface). A new level's patches come in a burst at its load: a pause of 5 s
// between two starts a new list.
struct PatchSeen {
    float pos[3], w, h;
};
std::vector<PatchSeen> g_patchesSeen;
DWORD g_patchSeenAt = 0;
CRITICAL_SECTION g_patchLock;
bool g_patchLockInit = false;
void NotePatch(const float* pos, float w, float h) {
    if (!g_patchLockInit) InitializeCriticalSection(&g_patchLock), g_patchLockInit = true;
    EnterCriticalSection(&g_patchLock);
    if (GetTickCount() - g_patchSeenAt > 5000) g_patchesSeen.clear();
    g_patchSeenAt = GetTickCount();
    if (w > 0 && h > 0 && !(pos[0] == 0 && pos[1] == 0 && pos[2] == 0)) g_patchesSeen.push_back({{pos[0], pos[1], pos[2]}, w, h});
    LeaveCriticalSection(&g_patchLock);
}
// ---- Harry stirring the water (0.50): his hands (and his feet in a kick) (headlook.cpp, world space) where they cross
// a hi-res patch's surface at speed make ripples, as a kick, a punch or a wave of the hands does
// (out of the swim states: swimming makes its own). A ripple every 0.08 s at most per limb, its
// strength from the speed.
double g_limbPrevT = 0;
float g_limbPrev[4][3] = {}, g_limbVel[4][3] = {};
double g_limbEmit[4] = {};
void LimbRipples(void* self) {
    if (!g_cfg.waterLimbs) return;
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (!h || IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) return;
    const int16_t st = *reinterpret_cast<const int16_t*>(h + 0x3DC);
    if (st == 54 || st == 89 || st == 111 || st == 33) return;
    float limbs[4][3];
    const double t = headlook::Limbs(limbs);
    if (t <= 0) return;
    if (t != g_limbPrevT) {  // a new sample: velocities
        const double dt = t - g_limbPrevT;
        for (int i = 0; i < 4; ++i)
            for (int k = 0; k < 3; ++k) g_limbVel[i][k] = dt > 0.001 && dt < 0.2 ? static_cast<float>((limbs[i][k] - g_limbPrev[i][k]) / dt) : 0.0f;
        std::memcpy(g_limbPrev, limbs, sizeof(limbs));
        g_limbPrevT = t;
    }
    const uint8_t* hp = static_cast<uint8_t*>(self) + kHiRes;
    const float cx = F32(hp, 0x1C4), cy = F32(hp, 0x1C8), hx = F32(hp, 0x1DC) / 2, hy = F32(hp, 0x1E0) / 2;
    float surface = 0;
    bool known = false;
    if (g_patchLockInit) {
        EnterCriticalSection(&g_patchLock);
        for (const PatchSeen& p : g_patchesSeen)
            if (std::fabs(p.pos[0] - cx) < 1.0f && std::fabs(p.pos[1] - cy) < 1.0f) surface = p.pos[2], known = true;
        LeaveCriticalSection(&g_patchLock);
    }
    if (!known) return;
    const double now = Seconds();
    for (int i = 0; i < 4; ++i) {
        const float* p = limbs[i];
        if (std::fabs(p[0] - cx) > hx || std::fabs(p[1] - cy) > hy || std::fabs(p[2] - surface) > 0.8f) continue;
        const float* v = g_limbVel[i];
        const float sp = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        // the feet already make the game's own splashes as Harry walks: theirs only for a kick (fast, and not
        // walking or running)
        if (i >= 2 && (sp < 12.0f || st == 8)) continue;
        if (sp < 4.0f || now - g_limbEmit[i] < 0.08) continue;
        g_limbEmit[i] = now;
        const float pos[2] = {p[0], p[1]}, vel[2] = {v[0] * 0.3f, v[1] * 0.3f};
        const float amp = sp / 25.0f < 0.15f ? 0.15f : sp / 25.0f > 0.9f ? 0.9f : sp / 25.0f;
        oAddRipple(self, pos, vel, amp, 0.8f);
    }
}

// ---- 0.62: drops falling off a wet Harry (wet.cpp, render thread) that land on hi-res water: a small ripple each,
// made here on the game thread by the patch they fell in
struct DripHit {
    float x, y, amp;
};
std::vector<DripHit> g_drips;
CRITICAL_SECTION g_dripLock;
volatile LONG g_dripLockInit = 0;
void DripLock() {
    if (InterlockedCompareExchange(&g_dripLockInit, 1, 0) == 0) InitializeCriticalSection(&g_dripLock), g_dripLockInit = 2;
    while (g_dripLockInit != 2) Sleep(0);
    EnterCriticalSection(&g_dripLock);
}
void DripRipples(void* self) {
    if (g_dripLockInit != 2 || g_drips.empty()) return;
    const uint8_t* hp = static_cast<uint8_t*>(self) + kHiRes;
    const float cx = F32(hp, 0x1C4), cy = F32(hp, 0x1C8), hx = F32(hp, 0x1DC) / 2, hy = F32(hp, 0x1E0) / 2;
    DripLock();
    for (size_t i = 0; i < g_drips.size();) {
        const DripHit& h = g_drips[i];
        if (std::fabs(h.x - cx) <= hx && std::fabs(h.y - cy) <= hy) {
            const float pos[2] = {h.x, h.y}, vel[2] = {0, 0};
            oAddRipple(self, pos, vel, h.amp, 0.5f);
            g_drips[i] = g_drips.back();
            g_drips.pop_back();
        } else {
            ++i;
        }
    }
    if (g_drips.size() > 64) g_drips.clear();  // fell where no patch is updated
    LeaveCriticalSection(&g_dripLock);
}

void __fastcall Update_H(void* self, void*) {
    if (g_testReq.pending) {
        const uint8_t* h = static_cast<uint8_t*>(self) + kHiRes;
        const float cx = F32(h, 0x1C4), cy = F32(h, 0x1C8), hx = F32(h, 0x1DC) / 2, hy = F32(h, 0x1E0) / 2;
        if (std::fabs(g_testReq.x - cx) <= hx && std::fabs(g_testReq.y - cy) <= hy && InterlockedExchange(&g_testReq.pending, 0)) {
            for (int i = 0; i < g_testReq.n; ++i) {
                const float pos[2] = {g_testReq.x + (i % 4) * 2.0f, g_testReq.y + (i / 4) * 2.0f}, vel[2] = {g_testReq.vx, g_testReq.vy};
                const uint32_t id = AddRipple_Test(self, pos, vel);
                g_testSteer.push_back({self, id});
            }
            g_testUntil = Seconds() + 8.0;
            LOG("water: test: %d ripple(s) at %.1f %.1f moving %.1f %.1f on patch %p, steered for 8 s", g_testReq.n, g_testReq.x, g_testReq.y, g_testReq.vx,
                g_testReq.vy, self);
        }
    }
    LimbRipples(self);
    DripRipples(self);
    if (!g_testSteer.empty()) {
        if (Seconds() > g_testUntil) g_testSteer.clear();
        else
            for (auto& t : g_testSteer)
                if (t.first == self)
                    if (uint8_t* r = static_cast<uint8_t*>(GetRipple_Test(self, t.second))) *reinterpret_cast<float*>(r + 0x24) = 0;  // kept alive
    }
    {
        static DWORD next = 0;
        if (GetTickCount() >= next) {
            next = GetTickCount() + 1500;
            if (GetPrivateProfileIntA("Debug", "WaterProbe", 0, ConfigPath())) {
                WritePrivateProfileStringA("Debug", "WaterProbe", "0", ConfigPath());
                InterlockedExchange(&g_wpArm, 1);
            }
        }
        if (InterlockedExchange(&g_wpArm, 0)) WpArm();
        if (g_wpUntil > 0) {
            static std::vector<void*> seen;
            if (WpOn()) {
                EnterCriticalSection(&g_wpLock);
                ++g_wpUpdates;
                LeaveCriticalSection(&g_wpLock);
                bool known = false;
                for (void* s : seen) known |= s == self;
                if (!known) seen.push_back(self), WpPatch(self, "updating");
            } else {
                g_wpUntil = 0;
                seen.clear();
                WpEnd();
            }
        }
    }
    const float* sp = reinterpret_cast<const float*>(static_cast<uint8_t*>(self) + kScrollSpeed);
    const bool flowing = sp[0] != 0.0f || sp[1] != 0.0f;
    static bool once = false;
    if (!once) once = true, LOG("water: first wave patch update: hi-res water %s, classic switch %d", HiResOn() ? "on" : "off", Classic(self) ? 1 : 0);
    if (g_cfg.waterFix && HiResOn() && !Classic(self) && flowing && !g_flowShader) MakeClassic(self, "a flowing texture");
    oUpdate(self);
    if (g_cfg.waterFix && g_flowShader && HiResOn() && !Classic(self) && flowing) {
        // what the classic path does each update (0x66D9EC..): scroll += speed / 60, kept in 0..1
        float* sc = reinterpret_cast<float*>(static_cast<uint8_t*>(self) + 0x1B4);
        if (Flow* f = FlowOf(self, true)) {
            for (int i = 0; i < 2; ++i) {
                float v = sc[i] + sp[i] * (1.0f / 60.0f);
                while (v > 1.0f) v -= 1.0f;
                while (v < 0.0f) v += 1.0f;
                sc[i] = v;
                f->scroll[i] = v;
            }
            f->seen = GetTickCount();
            // no flowing patch's draw recognised 15 s into this one while hi-res water was being drawn
            // (the shader or the texture lookup doesn't work out on this machine): the original
            // water for it, as before 0.30. Once one has been recognised, the others just haven't
            // been on screen yet.
            if (!f->tex && !g_anyMatch && (!g_waterVS || g_waterDraws > 0) && GetTickCount() - f->since > 15000) {
                MakeClassic(self, "a flowing texture (its hi-res draw not recognised)");
                f->patch = nullptr;
            }
        }
    }
    if (g_shadows.empty()) return;
    const double now = Seconds();
    for (size_t i = 0; i < g_shadows.size();) {
        Shadow* sh = g_shadows[i];
        if (sh->patch != self) {
            if (now - sh->last > 5.0) {  // its patch stopped updating (level gone)
                delete sh;
                g_shadows[i] = g_shadows.back();
                g_shadows.pop_back();
                continue;
            }
            ++i;
            continue;
        }
        const float dt = static_cast<float>(now - sh->last);
        sh->last = now;
        float& age = RF(sh, 0x24);
        const float life = RF(sh, 4) > 0.05f ? RF(sh, 4) : 0.05f;
        if (age < 0.0f || age > life + 0.25f || now - sh->touched > 20.0) {  // over
            delete sh;
            g_shadows[i] = g_shadows.back();
            g_shadows.pop_back();
            continue;
        }
        age += dt;
        RF(sh, 0x14) += RF(sh, 0x1C) * dt;
        RF(sh, 0x18) += RF(sh, 0x20) * dt;
        const float dx = RF(sh, 0x14) - sh->lastPos[0], dy = RF(sh, 0x18) - sh->lastPos[1];
        // a splash every half unit of travel (at most 20 a second); a still one only while its creator
        // keeps it alive (age reset), every 0.3 s; one that nobody touches fades with its age
        const bool moved = dx * dx + dy * dy > 0.25f;
        const bool kept = now - sh->touched < 0.2 && now - sh->lastEmit > 0.3;
        if ((moved || kept) && now - sh->lastEmit >= 0.05 && !Classic(self)) {
            const float pos[2] = {RF(sh, 0x14), RF(sh, 0x18)}, zero[2] = {0, 0};
            const float fade = 1.0f - age / (life + 0.25f);
            oAddRipple(self, pos, zero, sh->amp * 0.6f * (fade > 0.2f ? fade : 0.2f), 0.5f);
            if (WpOn()) {
                EnterCriticalSection(&g_wpLock);
                if (g_wpSplashes++ < 3)
                    LOG("waterprobe: stand-in %u (patch %p) splash at %.2f %.2f, amp %.4f, age %.2f of %.2f", sh->id, self, pos[0], pos[1],
                        sh->amp * 0.6f * (fade > 0.2f ? fade : 0.2f), age, life);
                LeaveCriticalSection(&g_wpLock);
            }
            sh->lastPos[0] = pos[0], sh->lastPos[1] = pos[1];
            sh->lastEmit = now;
        }
        ++i;
    }
}

uint32_t __fastcall AddRipple_H(void* self, void*, const float* pos, const float* vel, float amp, float life) {
    const uint32_t id = oAddRipple(self, pos, vel, amp, life);
    if (WpOn()) {
        void* at = __builtin_return_address(0);
        EnterCriticalSection(&g_wpLock);
        WpCaller* c = WpCallerOf(at);
        if (c && c->add++ < 3)
            LOG("waterprobe: AddRipple from %p on patch %p at %.2f %.2f, velocity %.2f %.2f, amp %.4f, life %.2f -> id %u", at, self, pos ? pos[0] : 0.0f,
                pos ? pos[1] : 0.0f, vel ? vel[0] : 0.0f, vel ? vel[1] : 0.0f, amp, life, id);
        LeaveCriticalSection(&g_wpLock);
    }
    if (g_cfg.waterFix && HiResOn() && !Classic(self) && pos && id && g_shadows.size() < 512) {
        Shadow* sh = new Shadow();
        std::memset(sh->r, 0, sizeof(sh->r));
        RF(sh, 0) = 0.75f;
        RF(sh, 4) = life;
        RF(sh, 8) = amp;
        RF(sh, 0xC) = RF(sh, 0x14) = pos[0];
        RF(sh, 0x10) = RF(sh, 0x18) = pos[1];
        if (vel) RF(sh, 0x1C) = vel[0], RF(sh, 0x20) = vel[1];
        *reinterpret_cast<uint32_t*>(sh->r + 0x38) = id;
        sh->patch = self;
        sh->id = id;
        sh->amp = amp;
        sh->lastPos[0] = pos[0], sh->lastPos[1] = pos[1];
        sh->last = sh->lastEmit = Seconds();
        sh->touched = sh->last - 1.0;
        g_shadows.push_back(sh);
    }
    return id;
}

// GetRipple(id): the game's list first, then the stand-ins (the creator steering its ripple)
using GetRipple_t = void*(__thiscall*)(void*, uint32_t);
GetRipple_t oGetRipple;
void WpGet(void* at, int what, uint32_t id, void* self) {  // what: 0 list, 1 stand-in, 2 not found
    EnterCriticalSection(&g_wpLock);
    if (WpCaller* c = WpCallerOf(at)) {
        int& n = what == 0 ? c->getList : what == 1 ? c->getShadow : c->getMiss;
        if (n++ < 2) LOG("waterprobe: GetRipple(%u) from %p on patch %p: %s", id, at, self, what == 0 ? "in the game's list" : what == 1 ? "a stand-in" : "NOT FOUND");
    }
    LeaveCriticalSection(&g_wpLock);
}
void* __fastcall GetRipple_H(void* self, void*, uint32_t id) {
    // on hi-res water the stand-in first: the game's list only drops its ripples one per tick (the
    // hi-res branch of 0x66CC30 deletes the first and stops), and a creator that steered the listed
    // copy meanwhile moved nothing that shows, while the stand-in aged out unseen (eels, raft: no effect)
    if (id && g_cfg.waterFix && HiResOn() && !Classic(self))
        for (Shadow* sh : g_shadows)
            if (sh->patch == self && sh->id == id) {
                sh->touched = Seconds();
                if (InterlockedIncrement(&g_shadowLookups) == 1) LOG("water: a ripple steered by its creator (raft, eels) follows on hi-res water");
                if (WpOn()) WpGet(__builtin_return_address(0), 1, id, self);
                return sh->r;
            }
    if (void* r = oGetRipple(self, id)) {
        if (WpOn()) WpGet(__builtin_return_address(0), 0, id, self);
        return r;
    }
    if (!id) return nullptr;
    for (Shadow* sh : g_shadows)
        if (sh->patch == self && sh->id == id) {
            sh->touched = Seconds();
            if (InterlockedIncrement(&g_shadowLookups) == 1) LOG("water: a ripple steered by its creator (raft, eels) follows on hi-res water");
            if (WpOn()) WpGet(__builtin_return_address(0), 1, id, self);
            return sh->r;
        }
    if (WpOn()) WpGet(__builtin_return_address(0), 2, id, self);
    return nullptr;
}

uint32_t AddRipple_Test(void* patch, const float* pos, const float* vel) { return AddRipple_H(patch, nullptr, pos, vel, 1.0f, 2.0f); }
void* GetRipple_Test(void* patch, uint32_t id) { return GetRipple_H(patch, nullptr, id); }

// ---- improved pixel shaders (same inputs and constants as the originals; c30/c31 are free)
const char kPS1[] =
    "ps_3_0\n"
    "def c8, 1, 4.5, 0, -1\n"
    "def c9, 4.5, 0.2, 1.2, 0\n"
    "def c30, 0.36, 0.48, 0.80, 0\n"   // sun direction (world, Z up)
    "def c31, 300, GLINT, 5, 0\n"
    "def c33, 0.43, 0.43, 0.31, 0.17\n"
    "def c34, 0.4, 0.03, 0, 0\n"      // glint power, glint strength ([Graphics] WaterGlint), Fresnel exponent
    "dcl_texcoord0 v2\n"
    "dcl_texcoord1 v3\n"
    "dcl_texcoord2 v4.xyz\n"
    "dcl_texcoord3 v5.xyz\n"
    "dcl_texcoord4 v6.xyz\n"
    "dcl_2d s0\n"
    "dcl_2d s1\n"
    "dcl_2d s2\n"
    "texld_pp r0, v2.xyxy, s0\n"
    "texld_pp r1, v2.xyxy, s1\n"
    "nrm_pp r4.xyz, v5\n"
    // the texture layer, less repetitive (0.43): read twice, the second time 0.43 as large and shifted,
    // and both pushed about by the wave normal, so its tiles no longer line up across the water
    "mad r11.xy, r4.xyxy, c34.y, v2.zwzw\n"
    "texld_pp r2, r11.xyxy, s2\n"
    "mad r11.zw, r11.xyxy, c33.xyxy, c33.zwzw\n"
    "texld_pp r12, r11.zwzw, s2\n"
    "lrp_pp r2, c34.x, r12, r2\n"
    "nrm_pp r7.xyz, v6\n"
    // sun glint first: r4.z is reused for the Fresnel term below (0.11-0.16 computed the glint
    // after that, with a broken normal: the bright streak across some water)
    "add r8.xyz, r7, c30\n"            // half vector
    "nrm r9.xyz, r8\n"
    "dp3_sat r9.w, r4, r9\n"
    "pow r9.w, r9.w, c31.x\n"
    "mul r9.w, r9.w, c31.y\n"
    "dp3_pp r4.w, r7, r4\n"
    "add_pp r5.w, -r4_abs.w, c8.x\n"
    "pow_pp r4.z, r5.w, c31.z\n"
    "mov_pp r4.w, c8.x\n"
    "add_pp r4.w, r4.w, -c22.x\n"
    "mad_pp r5.xyz, r4.w, r4.z, c22.x\n"
    "mov_pp r5.w, c8.x\n"
    "mad_pp r6, r0, r5, r0\n"       // (the original's mul by 4.5 just before is dead: overwritten)
    "mad_pp r0, r0, r1, r6\n"
    "mul_pp r0, r0, r1\n"
    "mad_pp r0, r0, r2, r2\n"
    "add_pp r0.xyz, r0, r9.w\n"
    "mov_pp oC0.xyz, r0\n"
    "mov_pp oC0.w, c8.x\n";

const char kPS2[] =
    "ps_3_0\n"
    "def c8, 1, 4.5, 0, -1\n"
    "def c9, 4.5, 0.2, 1.2, 0\n"
    "def c30, 0.36, 0.48, 0.80, 0\n"
    "def c31, 300, GLINT, 5, 0\n"
    "def c33, 0.43, 0.43, 0.31, 0.17\n"
    "def c34, 0.4, 0.03, 0, 0\n"
    "def c32, 0.7, 0.08, 2, 0\n"     // the light map's floor (see below)
    "dcl_texcoord0 v2\n"
    "dcl_texcoord1 v3\n"
    "dcl_texcoord2 v4.xyz\n"
    "dcl_texcoord3 v5.xyz\n"
    "dcl_texcoord4 v6.xyz\n"
    "dcl_2d s0\n"
    "dcl_2d s1\n"
    "dcl_2d s2\n"
    "dcl_2d s3\n"
    "texld_pp r0, v2.xyxy, s0\n"
    "texld_pp r1, v2.xyxy, s1\n"
    "nrm_pp r4.xyz, v5\n"
    "mad r11.xy, r4.xyxy, c34.y, v2.zwzw\n"   // the layer twice (see kPS1)
    "texld_pp r2, r11.xyxy, s2\n"
    "mad r11.zw, r11.xyxy, c33.xyxy, c33.zwzw\n"
    "texld_pp r12, r11.zwzw, s2\n"
    "lrp_pp r2, c34.x, r12, r2\n"
    "texld_pp r3, v3.xyxy, s3\n"
    // s3 is the patch's light map (shadows, light pools), multiplied in twice: where it is black the
    // water came out pitch black, with only the glint and the reflection on it, while the original
    // water keeps its texture there, dimmed. A floor: max(l, 0.7 l + 0.08) (unchanged from 0.27 up)
    "mad r10.xyz, r3, c32.x, c32.y\n"
    "max r3.xyz, r3, r10\n"
    "nrm_pp r7.xyz, v6\n"
    "add r8.xyz, r7, c30\n"
    "nrm r9.xyz, r8\n"
    "dp3_sat r9.w, r4, r9\n"
    "pow r9.w, r9.w, c31.x\n"
    "mul r9.w, r9.w, c31.y\n"
    "max_pp r8.w, r3.x, r3.y\n"
    "max_pp r8.w, r8.w, r3.z\n"     // reflection brightness: no glint where the reflection is dark
    "mul r9.w, r9.w, r8.w\n"
    "max r10.w, r3.x, r3.y\n"
    "max r10.w, r10.w, r3.z\n"      // and no glint in the light map's shadows
    "mul_sat r10.w, r10.w, c32.z\n"
    "mul r9.w, r9.w, r10.w\n"
    "dp3_pp r4.w, r7, r4\n"
    "add_pp r5.w, -r4_abs.w, c8.x\n"
    "pow_pp r4.z, r5.w, c31.z\n"
    "mov_pp r4.w, c8.x\n"
    "add_pp r4.w, r4.w, -c22.x\n"
    "mad_pp r5.xyz, r4.w, r4.z, c22.x\n"
    "mov_pp r5.w, c8.x\n"
    "mad_pp r6, r0, r5, r0\n"       // (the original's mul by 4.5 just before is dead: overwritten)
    "mad_pp r0, r0, r1, r6\n"
    "mad_pp r1, r0, r2, r2\n"
    "mul_pp r0, r1, r3\n"
    "mad_pp r0, r1, r3, r0\n"
    "add_pp r0.xyz, r0, r9.w\n"
    "mov_pp oC0.xyz, r0\n"
    "mov_pp oC0.w, c8.x\n";

// ---- simulation detail: EIWavePatch hi-res setup (0x6810E0, thiscall(pos*, width, height), ret 0xC)
// picks the wave simulation's grid per patch from its size: 64 cells up to 64 units, 128, 256, then
// 512 (+0x150 / +0x154), sets the cell scale (+0x1E4 / +0x1E8 = (n/2 + 1) * size / n) and later sizes
// the simulation's render surface and textures (and the surface mesh) from it. [Graphics]
// WaterDetail=2 doubles the grid (up to 1024), 4 and 8 multiply it further (up to 2048): finer waves
// and ripples, more triangles and a bigger simulation (GPU cost).
using Setup_t = void(__thiscall*)(void*, const float*, float, float);
bool g_reflectionKeep512 = false;  // the viewport sites didn't match: don't enlarge the target alone
Setup_t oSetup = nullptr;
void __fastcall Setup_H(void* self, void*, const float* pos, float w, float h) {
    const bool first = *(static_cast<uint8_t*>(self) + 0x1F8) == 0;
    oSetup(self, pos, w, h);
    if (first && pos) verbose::Log("water", "patch %p at %.1f %.1f %.1f, %.0f x %.0f units", self, pos[0], pos[1], pos[2], w, h);
    if (first && pos) NotePatch(pos, w, h);
    // the reflection: a render target per patch, +0x158 x +0x15C (512 x 512 from the constructor,
    // 0x680B8F), created with the simulation's textures on first use (0x681340: CreateTexture(w, h,
    // 1, RENDERTARGET, X8R8G8B8) into +0x104). [Graphics] WaterReflectionSize sets it; the render
    // surface that shadows.cpp enlarges at 0x692DDC is the water's texture layer, not the reflection.
    if (first && g_cfg.waterReflectionSize >= 128 && g_cfg.rtDepthFix && !g_reflectionKeep512) {
        int* rw = reinterpret_cast<int*>(static_cast<char*>(self) + 0x158);
        if (rw[0] == 512 && rw[1] == 512) {
            rw[0] = rw[1] = g_cfg.waterReflectionSize > 4096 ? 4096 : g_cfg.waterReflectionSize;
            static int n = 0;
            if (n++ < 4) LOG("water: patch %p reflection %dx%d (originally 512x512)", self, rw[0], rw[1]);
        }
    }
    if (!first || g_cfg.waterDetail <= 1) return;
    char* p = static_cast<char*>(self);
    int& nx = *reinterpret_cast<int*>(p + 0x150);
    int& ny = *reinterpret_cast<int*>(p + 0x154);
    const int f = g_cfg.waterDetail > 8 ? 8 : g_cfg.waterDetail;
    const int cap = f >= 4 ? 2048 : 1024;  // the simulation's render targets and the surface mesh grow with it
    nx = nx * f > cap ? cap : nx * f;
    ny = ny * f > cap ? cap : ny * f;
    *reinterpret_cast<float*>(p + 0x1E4) = (nx / 2.0f + 1.0f) * *reinterpret_cast<float*>(p + 0x1DC) / nx;
    *reinterpret_cast<float*>(p + 0x1E8) = (ny / 2.0f + 1.0f) * *reinterpret_cast<float*>(p + 0x1E0) / ny;
    static int n = 0;
    if (n++ < 20) LOG("water: patch %p (%.0f x %.0f units): simulation grid %dx%d", self, w, h, nx, ny);
}

// ---- splashes. The simulation takes a ripple as a splash: a quad drawn into its height texture
// (0x682560: the moving wake at H+0x1EC, then each queued splash; shader 0x8FE198 at 0x923414 /
// 0x923418) that adds (its texture - 0.5) * frame time, the quad +-0.0011 of the patch's half size
// (0x8AB578, read at 16 places). Its texture (64x64) is blank: every splash dug a flat square pit.
// On the game's own grids the quad was a quarter of a cell, so most splashes drew nothing and the
// rest one cell; on WaterDetail's fine grids two or three cells: small square pits, and the ripples
// that stay in one place (the eels' stand-ins, every 0.3 s) dug them deeper: the dark squares on the
// water. Now the splash texture holds a smooth round dip that rings out as waves, and [Graphics]
// WaterSplash sets its size in world units (at least 12 cells, so its shape is smooth on the grid): the step reads its half size from g_splashHalf, set
// for each patch before its step. 0 = the game's (and its blank texture).
float g_splashHalf[2] = {0.0011f, 0.0011f};
using Step_t = void(__thiscall*)(void*);
Step_t oStep = nullptr;
void __fastcall Step_H(void* h, void*) {
    const uint8_t* p = static_cast<uint8_t*>(h);
    const float sx = F32(p, 0x1DC), sy = F32(p, 0x1E0);
    const int nx = I32(p, 0x150), ny = I32(p, 0x154);
    float half[2] = {0.0011f, 0.0011f};
    if (sx > 1 && sy > 1 && nx > 0 && ny > 0) {
        const float w = g_cfg.waterSplash > 8 ? 8 : g_cfg.waterSplash;
        const float size[2] = {sx, sy}, cells[2] = {static_cast<float>(nx), static_cast<float>(ny)};
        for (int i = 0; i < 2; ++i) {
            const float byWorld = w / size[i];       // w across: w / 2 of the half size (-1..1)
            const float byCells = 12.0f / cells[i];  // 12 cells across (half: 6 of the 2 / cells per unit of -1..1)
            half[i] = byWorld > half[i] ? byWorld : half[i];
            half[i] = byCells > half[i] ? byCells : half[i];
        }
    }
    g_splashHalf[0] = half[0], g_splashHalf[1] = half[1];
    oStep(h);
}

// ---- the wave simulation's shader (HLSL at 0x8FD118, compiled at load for the step's vertex and pixel
// shaders, pushed at 0x680E7E and 0x680EA3). Its normal is the sum of four cross products of
// (cell size, height step, 0) and (0, height step, -cell size), in half precision. The cell size is
// 4 / grid (c17): with [Graphics] WaterDetail's finer grids (up to 2048 cells) the products of two
// cell sizes fall to ~4e-6, below what half precision holds; a GPU that computes "half" as 16-bit
// (DXVK passes the hint on) gets a zero normal on still water, normalizes it to NaN, and the
// surface draws black where the water is still. Now: every "half" is a float, and each cross
// product is taken of (1, step / cell, 0) and (0, step / cell, -1): the same direction (the
// original divided by cell size squared), no tiny numbers.
std::string g_simText;
bool HiResSimText() {
    if (!patch::MatchesHex(0x680E7E, "68 18 D1 8F 00") || !patch::MatchesHex(0x680EA3, "68 18 D1 8F 00")) {
        LOG("water: wave simulation shader sites not as expected: left alone");
        return false;
    }
    std::string t = reinterpret_cast<const char*>(0x8FD118);
    if (t.find("psSimulationGridSize") == std::string::npos) return false;
    for (size_t at = 0; (at = t.find("half", at)) != std::string::npos;) {  // half, half3, half4 -> float...
        const bool word = at == 0 || !(std::isalnum(static_cast<unsigned char>(t[at - 1])) || t[at - 1] == '_');
        if (word) t.replace(at, 4, "float"), at += 5;
        else at += 4;
    }
    int n = 0;
    const std::string ax = "float3(psSimulationGridSize.x, ", az = "float3(0.0, ";
    for (size_t at = 0; (at = t.find(ax, at)) != std::string::npos; ++n) {  // (g, d, 0) -> (1, d / g, 0)
        const size_t e = t.find(", 0.0)", at + ax.size());
        if (e == std::string::npos) return false;
        const std::string d = t.substr(at + ax.size(), e - at - ax.size());
        const std::string r = "float3(1.0, (" + d + ") / psSimulationGridSize.x, 0.0)";
        t.replace(at, e + 6 - at, r);
        at += r.size();
    }
    for (size_t at = 0; (at = t.find(az, at)) != std::string::npos;) {  // (0, d, -g) -> (0, d / g, -1)
        const size_t e = t.find(", -psSimulationGridSize.z)", at + az.size());
        if (e == std::string::npos || e - at > 80) {
            at += az.size();
            continue;
        }
        const std::string d = t.substr(at + az.size(), e - at - az.size());
        const std::string r = "float3(0.0, (" + d + ") / psSimulationGridSize.z, -1.0)";
        t.replace(at, e + std::strlen(", -psSimulationGridSize.z)") - at, r);
        at += r.size();
        ++n;
    }
    if (n != 8) {
        LOG("water: wave simulation shader not as expected (%d of 8 normal terms): left alone", n);
        return false;
    }
    // The step draws a quad from -1 to 1 with texture coordinates 0 to 1 (0x682BE0..), so in Direct3D 9
    // each cell is read at its texel's corner, not its centre, with point sampling: which neighbour a
    // cell reads then depends on rounding, differently from GPU to GPU, and the step mixes up
    // neighbours: a checkerboard grows wherever the water moves. Half a cell moves the reads to the centres.
    const std::string ps = "pixelShader(VertexShaderOutput v) : COLOR";
    const size_t at = t.find(ps), brace = at == std::string::npos ? at : t.find('{', at);
    if (brace == std::string::npos) {
        LOG("water: wave simulation shader not as expected (no pixel shader): left alone");
        return false;
    }
    t.insert(brace + 1, "\n  v.texCoord += 0.5 * float2(psSimulationTexCoordDelta_x2y1.x, psSimulationTexCoordDelta_x1y2.y);\n");
    g_simText = t;
    return true;
}

void PatchShader(uintptr_t pushSite, uintptr_t original, const char* replacement) {
    char hex[24];
    snprintf(hex, sizeof(hex), "68 %02X %02X %02X %02X", static_cast<unsigned>(original & 0xFF), static_cast<unsigned>((original >> 8) & 0xFF),
             static_cast<unsigned>((original >> 16) & 0xFF), static_cast<unsigned>(original >> 24));
    if (!patch::MatchesHex(pushSite, hex)) {
        LOG("water: shader site %06X not recognised", static_cast<unsigned>(pushSite));
        return;
    }
    const uint32_t p = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(replacement));
    patch::Write(pushSite + 1, &p, 4);
}

// ---- render thread: the water vertex shader and its draws
constexpr DWORD kMarker = 0x449A5000;  // 1234.5f: "def c67, 1234.5, ..." marks our shader's bytecode
std::string g_vsText;
using CreateVS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const DWORD*, IDirect3DVertexShader9**);
using SetVS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DVertexShader9*);
using SetTex_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9*);
using DIP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
using DP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
CreateVS_t oCreateVS = nullptr;
SetVS_t oSetVS = nullptr;
SetTex_t oSetTex = nullptr;
DIP_t oDIP = nullptr;
DP_t oDP = nullptr;
IDirect3DVertexShader9* g_curVS = nullptr;
IDirect3DBaseTexture9* g_vtex = nullptr;  // vertex sampler 0 (D3DVERTEXTEXTURESAMPLER0)

HRESULT STDMETHODCALLTYPE CreateVS_H(IDirect3DDevice9* d, const DWORD* fn, IDirect3DVertexShader9** out) {
    const HRESULT hr = oCreateVS(d, fn, out);
    if (SUCCEEDED(hr) && fn && out && *out) {
        for (int i = 0; i < 2048 && fn[i] != 0x0000FFFF; ++i)
            if (fn[i] == kMarker) {
                g_waterVS = *out;
                LOG("water: hi-res water vertex shader with the texture scroll in use");
                break;
            }
    }
    return hr;
}
HRESULT STDMETHODCALLTYPE SetVS_H(IDirect3DDevice9* d, IDirect3DVertexShader9* vs) {
    g_curVS = vs;
    return oSetVS(d, vs);
}
HRESULT STDMETHODCALLTYPE SetTex_H(IDirect3DDevice9* d, DWORD stage, IDirect3DBaseTexture9* t) {
    if (stage == D3DVERTEXTEXTURESAMPLER0) g_vtex = t;
    return oSetTex(d, stage, t);
}

// Is `tex` this patch's: its pointer in the patch object, or one level down (the engine's texture
// objects keep the D3D texture in their first bytes)?
bool PatchHas(const void* patch, const void* tex) {
    const uintptr_t want = reinterpret_cast<uintptr_t>(tex);
    if (IsBadReadPtr(patch, 0x800)) return false;
    const uintptr_t* p = static_cast<const uintptr_t*>(patch);
    for (int i = 0; i < 0x800 / 4; ++i) {
        if (p[i] == want) return true;
        if (p[i] < 0x10000 || (p[i] & 3) || IsBadReadPtr(reinterpret_cast<void*>(p[i]), 0x40)) continue;
        const uintptr_t* q = reinterpret_cast<const uintptr_t*>(p[i]);
        for (int k = 0; k < 0x40 / 4; ++k)
            if (q[k] == want) return true;
    }
    return false;
}
// ---- the probe's render side: one frame's water draws, their textures written as pictures
using SetPS_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DPixelShader9*);
using DPUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
SetPS_t oSetPS = nullptr;
DPUP_t oDPUP = nullptr;
IDirect3DPixelShader9* g_curPS = nullptr;
DWORD g_wpRenderUntil = 0;
std::vector<void*> g_wpDumped;
int g_wpSurfaces = 0;
float Half(uint16_t h) {
    const uint32_t s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    uint32_t f;
    if (e == 0) {
        if (!m) f = s << 31;
        else {
            float v = std::ldexp(static_cast<float>(m), -24);
            return s ? -v : v;
        }
    } else if (e == 31) f = (s << 31) | 0x7F800000 | (m << 13);
    else f = (s << 31) | ((e + 112) << 23) | (m << 13);
    float v;
    std::memcpy(&v, &f, 4);
    return v;
}
// one pixel's channels (r, g, b, a) as floats; false for a format not read here
bool Texel(D3DFORMAT fmt, const uint8_t* row, UINT x, float* c) {
    c[0] = c[1] = c[2] = 0, c[3] = 1;
    switch (fmt) {
    case D3DFMT_A8R8G8B8:
    case D3DFMT_X8R8G8B8: {
        const uint8_t* p = row + x * 4;
        c[0] = p[2] / 255.0f, c[1] = p[1] / 255.0f, c[2] = p[0] / 255.0f, c[3] = fmt == D3DFMT_A8R8G8B8 ? p[3] / 255.0f : 1.0f;
        return true;
    }
    case D3DFMT_R32F: std::memcpy(c, row + x * 4, 4); return true;
    case D3DFMT_G32R32F: std::memcpy(c, row + x * 8, 8); return true;
    case D3DFMT_A32B32G32R32F: std::memcpy(c, row + x * 16, 16); return true;
    case D3DFMT_R16F: c[0] = Half(*reinterpret_cast<const uint16_t*>(row + x * 2)); return true;
    case D3DFMT_G16R16F:
        for (int i = 0; i < 2; ++i) c[i] = Half(reinterpret_cast<const uint16_t*>(row + x * 4)[i]);
        return true;
    case D3DFMT_A16B16G16R16F:
        for (int i = 0; i < 4; ++i) c[i] = Half(reinterpret_cast<const uint16_t*>(row + x * 8)[i]);
        return true;
    case D3DFMT_L8: c[0] = c[1] = c[2] = row[x] / 255.0f; return true;
    case D3DFMT_A8L8: c[0] = c[1] = c[2] = row[x * 2] / 255.0f, c[3] = row[x * 2 + 1] / 255.0f; return true;
    case D3DFMT_A8: c[3] = row[x] / 255.0f; return true;
    default: return false;
    }
}
// DXT1/3/5 to A8R8G8B8 (the colour block; DXT3/5 alpha left at 1): the probe reads compressed
// textures through this
bool Undxt(D3DFORMAT fmt, const D3DLOCKED_RECT& lr, UINT w, UINT h, std::vector<uint8_t>& out) {
    const int bs = fmt == D3DFMT_DXT1 ? 8 : (fmt == D3DFMT_DXT3 || fmt == D3DFMT_DXT5) ? 16 : 0;
    if (!bs) return false;
    out.assign(static_cast<size_t>(w) * h * 4, 255);
    for (UINT by = 0; by < (h + 3) / 4; ++by)
        for (UINT bx = 0; bx < (w + 3) / 4; ++bx) {
            const uint8_t* b = static_cast<const uint8_t*>(lr.pBits) + static_cast<size_t>(by) * lr.Pitch + bx * bs + (bs == 16 ? 8 : 0);
            const uint16_t c0 = static_cast<uint16_t>(b[0] | (b[1] << 8)), c1 = static_cast<uint16_t>(b[2] | (b[3] << 8));
            uint8_t pal[4][4];
            auto unpack = [](uint16_t v, uint8_t* o) {
                o[0] = static_cast<uint8_t>(((v >> 11) & 31) * 255 / 31), o[1] = static_cast<uint8_t>(((v >> 5) & 63) * 255 / 63);
                o[2] = static_cast<uint8_t>((v & 31) * 255 / 31), o[3] = 255;
            };
            unpack(c0, pal[0]);
            unpack(c1, pal[1]);
            for (int i = 0; i < 3; ++i) {
                if (c0 > c1 || bs == 16) {
                    pal[2][i] = static_cast<uint8_t>((2 * pal[0][i] + pal[1][i]) / 3), pal[3][i] = static_cast<uint8_t>((pal[0][i] + 2 * pal[1][i]) / 3);
                } else {
                    pal[2][i] = static_cast<uint8_t>((pal[0][i] + pal[1][i]) / 2), pal[3][i] = 0;
                }
            }
            pal[2][3] = 255, pal[3][3] = (c0 > c1 || bs == 16) ? 255 : 0;
            const uint32_t bits = b[4] | (b[5] << 8) | (b[6] << 16) | (static_cast<uint32_t>(b[7]) << 24);
            for (int py = 0; py < 4; ++py)
                for (int px = 0; px < 4; ++px) {
                    const UINT x = bx * 4 + px, y = by * 4 + py;
                    if (x >= w || y >= h) continue;
                    const uint8_t* c = pal[(bits >> (2 * (py * 4 + px))) & 3];
                    uint8_t* o = &out[(static_cast<size_t>(y) * w + x) * 4];
                    o[0] = c[2], o[1] = c[1], o[2] = c[0], o[3] = c[3];  // B G R A
                }
        }
    return true;
}
std::string WpPath(const char* name) {
    std::string p = ConfigPath();
    return p.substr(0, p.find_last_of("\\/") + 1) + name;
}
void WpSaveBmp(const std::string& path, const std::vector<uint8_t>& rgb, int w, int h) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    const int row = (w * 3 + 3) & ~3;
    const uint32_t size = 54 + static_cast<uint32_t>(row * h);
    uint8_t hd[54] = {'B', 'M'};
    std::memcpy(hd + 2, &size, 4);
    hd[10] = 54, hd[14] = 40;
    std::memcpy(hd + 18, &w, 4);
    std::memcpy(hd + 22, &h, 4);
    hd[26] = 1, hd[28] = 24;
    std::fwrite(hd, 1, 54, f);
    std::vector<uint8_t> line(static_cast<size_t>(row), 0);
    for (int y = h - 1; y >= 0; --y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
            line[x * 3] = p[2], line[x * 3 + 1] = p[1], line[x * 3 + 2] = p[0];
        }
        std::fwrite(line.data(), 1, line.size(), f);
    }
    std::fclose(f);
}
// "512x512 fmt 21 (DEFAULT, RT, 1 levels)"
std::string TexDesc(IDirect3DBaseTexture9* t) {
    if (!t) return "none";
    char b[128];
    if (t->GetType() != D3DRTYPE_TEXTURE) {
        std::snprintf(b, sizeof(b), "%p (type %d)", static_cast<void*>(t), static_cast<int>(t->GetType()));
        return b;
    }
    D3DSURFACE_DESC sd = {};
    static_cast<IDirect3DTexture9*>(t)->GetLevelDesc(0, &sd);
    std::snprintf(b, sizeof(b), "%p %ux%u fmt %d (%s%s, %lu levels)", static_cast<void*>(t), sd.Width, sd.Height, static_cast<int>(sd.Format),
                  sd.Pool == D3DPOOL_DEFAULT ? "default" : sd.Pool == D3DPOOL_MANAGED ? "managed" : "other", sd.Usage & D3DUSAGE_RENDERTARGET ? ", target" : "",
                  static_cast<unsigned long>(t->GetLevelCount()));
    return b;
}
// writes the texture's top level as ptlefix_probe_water_<n>.bmp and logs its channels' ranges
void WpDump(IDirect3DDevice9* d, IDirect3DBaseTexture9* bt, const char* role) {
    if (!bt || bt->GetType() != D3DRTYPE_TEXTURE || g_wpDumped.size() >= 16) return;
    for (void* v : g_wpDumped)
        if (v == bt) return;
    g_wpDumped.push_back(bt);
    const int n = static_cast<int>(g_wpDumped.size());
    IDirect3DTexture9* t = static_cast<IDirect3DTexture9*>(bt);
    D3DSURFACE_DESC sd = {};
    t->GetLevelDesc(0, &sd);
    IDirect3DSurface9 *s = nullptr, *sys = nullptr;
    if (FAILED(t->GetSurfaceLevel(0, &s)) || !s) return;
    D3DLOCKED_RECT lr = {};
    bool locked = false;
    if (sd.Pool == D3DPOOL_DEFAULT) {
        // a render target texture: copied (point-sampled, at most 512 across) into a plain render
        // target first, which is read back (Wine's wined3d crashed reading a big float texture directly)
        UINT w = sd.Width, h = sd.Height;
        while (w > 512 || h > 512) w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1;
        IDirect3DSurface9* plain = nullptr;
        if ((sd.Usage & D3DUSAGE_RENDERTARGET) && SUCCEEDED(d->CreateRenderTarget(w, h, sd.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &plain, nullptr)) &&
            SUCCEEDED(d->StretchRect(s, nullptr, plain, nullptr, D3DTEXF_POINT)) &&
            SUCCEEDED(d->CreateOffscreenPlainSurface(w, h, sd.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) && SUCCEEDED(d->GetRenderTargetData(plain, sys))) {
            locked = SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY));
            sd.Width = w, sd.Height = h;
        }
        if (plain) plain->Release();
    } else {
        locked = SUCCEEDED(s->LockRect(&lr, nullptr, D3DLOCK_READONLY));
    }
    if (!locked) {
        LOG("waterprobe:   texture %d (%s, %s) could not be read", n, role, TexDesc(bt).c_str());
        if (sys) sys->Release();
        s->Release();
        return;
    }
    const UINT w = sd.Width, h = sd.Height;
    std::vector<uint8_t> unpacked;
    D3DLOCKED_RECT orig = lr;
    if (Undxt(sd.Format, lr, w, h, unpacked)) {
        lr.pBits = unpacked.data(), lr.Pitch = static_cast<INT>(w * 4);
        sd.Format = D3DFMT_A8R8G8B8;
    }
    float lo[4] = {1e30f, 1e30f, 1e30f, 1e30f}, hi[4] = {-1e30f, -1e30f, -1e30f, -1e30f};
    long nan = 0, inf = 0;
    float c[4];
    bool known = true;
    for (UINT y = 0; y < h && known; ++y)
        for (UINT x = 0; x < w; ++x) {
            if (!Texel(sd.Format, static_cast<const uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch, x, c)) {
                known = false;
                break;
            }
            for (int i = 0; i < 4; ++i) {
                if (c[i] != c[i]) {
                    ++nan;
                    continue;
                }
                if (c[i] > 3e38f || c[i] < -3e38f) {
                    ++inf;
                    continue;
                }
                lo[i] = c[i] < lo[i] ? c[i] : lo[i], hi[i] = c[i] > hi[i] ? c[i] : hi[i];
            }
        }
    if (!known) {
        LOG("waterprobe:   texture %d (%s, %s): format not read", n, role, TexDesc(bt).c_str());
    } else {
        // the picture: r, g, b each scaled from its own range (a float texture's values are not colours)
        const bool fl = sd.Format != D3DFMT_A8R8G8B8 && sd.Format != D3DFMT_X8R8G8B8;
        std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
        for (UINT y = 0; y < h; ++y)
            for (UINT x = 0; x < w; ++x) {
                Texel(sd.Format, static_cast<const uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch, x, c);
                uint8_t* o = &rgb[(static_cast<size_t>(y) * w + x) * 3];
                bool bad = false, big = false;
                for (int i = 0; i < 3; ++i) {
                    if (c[i] != c[i]) bad = true;
                    else if (c[i] > 3e38f || c[i] < -3e38f) big = true;
                    float v = fl ? (hi[i] > lo[i] ? (c[i] - lo[i]) / (hi[i] - lo[i]) : 0.5f) : c[i];
                    v = v < 0 ? 0 : v > 1 ? 1 : v;
                    o[i] = static_cast<uint8_t>(v * 255.0f + 0.5f);
                }
                if (bad) o[0] = 255, o[1] = 0, o[2] = 255;
                else if (big) o[0] = 255, o[1] = 255, o[2] = 0;
            }
        char name[64];
        std::snprintf(name, sizeof(name), "ptlefix_probe_water_%d.bmp", n);
        WpSaveBmp(WpPath(name), rgb, static_cast<int>(w), static_cast<int>(h));
        LOG("waterprobe:   texture %d (%s, %s) -> %s: r %.4g..%.4g g %.4g..%.4g b %.4g..%.4g a %.4g..%.4g, NaN %ld, Inf %ld", n, role, TexDesc(bt).c_str(),
            name, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], lo[3], hi[3], nan, inf);
    }
    (void)orig;
    if (sys) sys->UnlockRect(), sys->Release();
    else s->UnlockRect();
    s->Release();
}
// a water-related draw while the probe records: the hi-res water surface (its vertex shader), the
// simulation's own draws (DrawPrimitiveUP into a texture: splashes, the wave step)
void WpDraw(IDirect3DDevice9* d, const char* kind, UINT count) {
    if (g_wpRender <= 0) return;
    if (!g_wpRenderUntil) g_wpRenderUntil = GetTickCount() + 8000, g_wpDumped.clear(), g_wpSurfaces = 0;
    if (GetTickCount() > g_wpRenderUntil) {
        InterlockedExchange(&g_wpRender, 0);
        g_wpRenderUntil = 0;
        LOG("waterprobe: render side done");
        return;
    }
    InterlockedDecrement(&g_wpRender);
    IDirect3DSurface9* rt = nullptr;
    d->GetRenderTarget(0, &rt);
    D3DSURFACE_DESC rd = {};
    if (rt) rt->GetDesc(&rd), rt->Release();
    DWORD ab = 0, sb = 0, db = 0, ze = 0, zw = 0, cw = 0;
    d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab);
    d->GetRenderState(D3DRS_SRCBLEND, &sb);
    d->GetRenderState(D3DRS_DESTBLEND, &db);
    d->GetRenderState(D3DRS_ZENABLE, &ze);
    d->GetRenderState(D3DRS_ZWRITEENABLE, &zw);
    d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
    // the device's own pixel shader: the one we saw set (g_curPS) can differ after a state block put
    // another back (ssao.cpp), and a null one here means the water draws without its shader
    IDirect3DPixelShader9* devPS = nullptr;
    d->GetPixelShader(&devPS);
    if (devPS) devPS->Release();
    float c66[4] = {}, c22[4] = {};
    d->GetVertexShaderConstantF(66, c66, 1);
    d->GetPixelShaderConstantF(22, c22, 1);
    LOG("waterprobe: draw %s (%u prims), vs %p%s ps %p, target %p %ux%u fmt %d, blend %lu %lu/%lu, z %lu write %lu, colour mask %lX, c66 %.3f %.3f, "
        "ps c22 %.3f",
        kind, count, static_cast<void*>(g_curVS), g_curVS && g_curVS == g_waterVS ? " (hi-res water)" : "", static_cast<void*>(devPS), static_cast<void*>(rt),
        rd.Width, rd.Height, static_cast<int>(rd.Format), ab, sb, db, ze, zw, cw, c66[0], c66[1], c22[0]);
    IDirect3DBaseTexture9* tx[5] = {g_vtex, nullptr, nullptr, nullptr, nullptr};
    for (DWORD i = 0; i < 4; ++i) {
        d->GetTexture(i, &tx[i + 1]);
        if (tx[i + 1]) tx[i + 1]->Release();  // the stage still holds it
    }
    static const char* const kRole[5] = {"vertex sampler: wave height and normal", "s0", "s1", "s2", "s3"};
    for (int i = 0; i < 5; ++i) {
        if (!tx[i]) continue;
        const DWORD st = i == 0 ? D3DVERTEXTEXTURESAMPLER0 : static_cast<DWORD>(i - 1);
        DWORD mn = 0, mg = 0, mp = 0, au = 0, av = 0, an = 0;
        d->GetSamplerState(st, D3DSAMP_MINFILTER, &mn);
        d->GetSamplerState(st, D3DSAMP_MAGFILTER, &mg);
        d->GetSamplerState(st, D3DSAMP_MIPFILTER, &mp);
        d->GetSamplerState(st, D3DSAMP_ADDRESSU, &au);
        d->GetSamplerState(st, D3DSAMP_ADDRESSV, &av);
        d->GetSamplerState(st, D3DSAMP_MAXANISOTROPY, &an);
        LOG("waterprobe:   %s: %s, filter min %lu mag %lu mip %lu (aniso %lu), address %lu %lu", kRole[i], TexDesc(tx[i]).c_str(), mn, mg, mp, an, au, av);
    }
    if (g_curVS && g_curVS == g_waterVS) {
        // every patch's wave texture; the other textures of the first patch drawn only
        WpDump(d, tx[0], kRole[0]);
        if (g_wpSurfaces++ == 0)
            for (int i = 1; i < 5; ++i) WpDump(d, tx[i], kRole[i]);
    }
    else  // the simulation's own small textures: the wave step's dampening map (s2), a splash's shape (s0)
        for (int i = 1; i < 5; ++i) {
            if (!tx[i] || tx[i]->GetType() != D3DRTYPE_TEXTURE) continue;
            D3DSURFACE_DESC sd = {};
            static_cast<IDirect3DTexture9*>(tx[i])->GetLevelDesc(0, &sd);
            if (sd.Pool == D3DPOOL_MANAGED) WpDump(d, tx[i], i == 3 ? "s2 of the wave step: dampening" : i == 1 && db == D3DBLEND_ONE ? "s0 of a splash: its shape" : kRole[i]);
        }
}
HRESULT STDMETHODCALLTYPE SetPS_H(IDirect3DDevice9* d, IDirect3DPixelShader9* ps) {
    g_curPS = ps;
    return oSetPS(d, ps);
}
// the splash's texture (our own: the game's blank one may be shared): a smooth round dip, r = 1 at
// the quad's edges (a sharp-edged or single-cell one leaves a checkerboard the step can't carry away)
IDirect3DTexture9* g_splashTex = nullptr;
bool g_splashTried = false;
IDirect3DTexture9* SplashTex(IDirect3DDevice9* d) {
    if (g_splashTex || g_splashTried) return g_splashTex;
    g_splashTried = true;
    if (FAILED(d->CreateTexture(64, 64, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_splashTex, nullptr))) {
        LOG("water: splash texture not created: splashes keep the game's shape");
        return g_splashTex = nullptr;
    }
    for (DWORD lv = 0; lv < g_splashTex->GetLevelCount(); ++lv) {
        D3DSURFACE_DESC sd = {};
        D3DLOCKED_RECT lr;
        if (FAILED(g_splashTex->GetLevelDesc(lv, &sd)) || FAILED(g_splashTex->LockRect(lv, &lr, nullptr, 0))) continue;
        for (UINT y = 0; y < sd.Height; ++y)
            for (UINT x = 0; x < sd.Width; ++x) {
                const float u = (x + 0.5f) / sd.Width * 2 - 1, w = (y + 0.5f) / sd.Height * 2 - 1;
                const float r2 = u * u + w * w;
                const float edge = r2 >= 1.0f ? 0.0f : (1.0f - r2) * (1.0f - r2);  // to zero at the quad's edge
                const float h = std::exp(-r2 / (2.0f * 0.33f * 0.33f)) * edge;   // a smooth dip: the waves ring out from it
                const float val = 0.5f - 0.3f * h;                                  // (val - 0.5): -0.3 at the centre (the game's pit: -0.5)
                const uint32_t c = static_cast<uint32_t>(val < 0 ? 0 : val > 1 ? 255 : val * 255.0f + 0.5f);
                reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(lr.pBits) + y * lr.Pitch)[x] = 0xFF000000u | (c << 16) | (c << 8) | c;
            }
        g_splashTex->UnlockRect(lv);
    }
    LOG("water: splash shape made: a ripple instead of a square pit");
    return g_splashTex;
}
HRESULT STDMETHODCALLTYPE DPUP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT cnt, const void* v, UINT stride) {
    if (oStep && g_curPS && g_curPS == *reinterpret_cast<IDirect3DPixelShader9* const volatile*>(0x923418))
        if (IDirect3DTexture9* sp = SplashTex(d)) {
            IDirect3DBaseTexture9* old = nullptr;
            d->GetTexture(0, &old);
            d->SetTexture(0, sp);
            if (g_wpRender > 0) WpDraw(d, "a splash (our shape)", cnt);
            const HRESULT hr = oDPUP(d, t, cnt, v, stride);
            d->SetTexture(0, old);
            if (old) old->Release();
            return hr;
        }
    if (g_wpRender > 0) {
        IDirect3DSurface9* rt = nullptr;
        d->GetRenderTarget(0, &rt);
        IDirect3DSurface9* bb = nullptr;
        d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
        if (rt != bb) WpDraw(d, "UP into a texture", cnt);
        if (rt) rt->Release();
        if (bb) bb->Release();
    }
    return oDPUP(d, t, cnt, v, stride);
}

void BeforeDraw(IDirect3DDevice9* d) {
    if (g_wpRender > 0 && g_waterVS && g_curVS == g_waterVS) WpDraw(d, "water surface", 0);
    if (!g_waterVS || g_curVS != g_waterVS) return;
    if (g_waterDraws < 1000000) ++g_waterDraws;
    float c[4] = {0, 0, 0, 0};
    if (g_vtex) {
        const LONG n = g_flowCount;
        Flow* hit = nullptr;
        for (LONG i = 0; i < n && !hit; ++i)
            if (g_flow[i].tex == g_vtex && GetTickCount() - g_flow[i].seen < 3000) hit = &g_flow[i];
        for (LONG i = 0; i < n && !hit; ++i)
            if (!g_flow[i].tex && GetTickCount() - g_flow[i].seen < 3000 && PatchHas(g_flow[i].patch, g_vtex)) {
                g_flow[i].tex = g_vtex;
                hit = &g_flow[i];
                static int logged = 0;
                if (logged++ < 8) LOG("water: flowing patch %p found by its wave texture %p", g_flow[i].patch, static_cast<void*>(g_vtex));
            }
        if (hit) c[0] = hit->scroll[0], c[1] = hit->scroll[1], g_anyMatch = true;
    }
    d->SetVertexShaderConstantF(66, c, 1);  // every draw: c66 may hold another shader's value
    // the see-through water's constants (kPS1/kPS2's alpha): c36 = 1 - clarity, clarity, and the wave
    // slope's ramp (0 under a slope of 0.12, 1 from 0.42); c37.x = how much the waves add back
    const float k = g_cfg.waterClarity < 0 ? 0.0f : g_cfg.waterClarity > 0.9f ? 0.9f : g_cfg.waterClarity;
    const float w = g_cfg.waterWaveStrength < 0 ? 0.0f : g_cfg.waterWaveStrength > 1 ? 1.0f : g_cfg.waterWaveStrength;
    const float ps[8] = {1.0f - k, k, 1.0f / 0.3f, -0.12f / 0.3f, w, 0, 0, 0};
    d->SetPixelShaderConstantF(36, ps, 2);
}
// [Graphics] WaterReflectionCull (0.53): each water surface drawn into the screen is measured with an
// occlusion query, tied to the reflection target it samples (s0 / s1); ssao.cpp skips the reflection
// passes of water that is not drawn or hidden (see ReflWanted there)
struct OccQ {
    IDirect3DQuery9* q;
    void* refl;
    unsigned frame;
};
std::vector<OccQ> g_occPending;
std::vector<IDirect3DQuery9*> g_occFree;
IDirect3DDevice9* g_occDev = nullptr;
void PollQueries() {
    for (size_t i = 0; i < g_occPending.size();) {
        DWORD px = 0;
        const HRESULT hr = g_occPending[i].q->GetData(&px, sizeof(px), 0);
        if (hr == S_OK) {
            ssao::ReflectionDrawn(g_occPending[i].refl, px, true, g_occPending[i].frame);
            g_occFree.push_back(g_occPending[i].q);
            g_occPending.erase(g_occPending.begin() + static_cast<long>(i));
        } else if (hr != S_FALSE || ssao::FrameNo() - g_occPending[i].frame > 30) {  // lost or stuck: dropped
            g_occPending[i].q->Release();
            g_occPending.erase(g_occPending.begin() + static_cast<long>(i));
        } else {
            ++i;
        }
    }
}
// the reflection target a water draw samples, or null
void* ReflectionOf(IDirect3DDevice9* d) {
    for (DWORD st = 0; st < 2; ++st) {
        IDirect3DBaseTexture9* bt = nullptr;
        if (FAILED(d->GetTexture(st, &bt)) || !bt) continue;
        IDirect3DTexture9* t = nullptr;
        void* found = nullptr;
        if (bt->GetType() == D3DRTYPE_TEXTURE && SUCCEEDED(bt->QueryInterface(IID_IDirect3DTexture9, reinterpret_cast<void**>(&t))) && t) {
            IDirect3DSurface9* s = nullptr;
            if (SUCCEEDED(t->GetSurfaceLevel(0, &s)) && s) {
                if (ssao::IsReflectionSurface(s)) found = s;
                s->Release();
            }
            t->Release();
        }
        bt->Release();
        if (found) return found;
    }
    return nullptr;
}
IDirect3DQuery9* BeginQuery(IDirect3DDevice9* d, void*& refl) {
    refl = nullptr;
    if (g_cfg.waterReflections < 1 || !g_waterVS || g_curVS != g_waterVS) return nullptr;
    if (d != g_occDev) ReleaseQueries(), g_occDev = d;
    PollQueries();
    IDirect3DSurface9* rt = nullptr;  // into the screen only
    if (FAILED(d->GetRenderTarget(0, &rt)) || !rt) return nullptr;
    const bool reflTarget = ssao::IsReflectionSurface(rt);
    rt->Release();
    if (reflTarget) return nullptr;
    refl = ReflectionOf(d);
    if (!refl) return nullptr;
    ssao::ReflectionDrawn(refl, 0, false, 0);
    // 0.60: no occlusion query any more. Polling them made DXVK flush its work early (and the answer came a
    // frame or two late, so water coming into view showed an old reflection); the water being drawn on
    // screen at all is what decides now.
    return nullptr;
    if (g_occPending.size() > 64) return nullptr;
    IDirect3DQuery9* q = nullptr;
    if (!g_occFree.empty()) q = g_occFree.back(), g_occFree.pop_back();
    else if (FAILED(d->CreateQuery(D3DQUERYTYPE_OCCLUSION, &q))) q = nullptr;
    if (q) q->Issue(D3DISSUE_BEGIN);
    return q;
}
void EndQuery(IDirect3DQuery9* q, void* refl) {
    if (!q) return;
    q->Issue(D3DISSUE_END);
    g_occPending.push_back({q, refl, ssao::FrameNo()});
}
// [Graphics] WaterClarity: the surface blends over what was drawn under it (its alpha from the shader)
struct Blend {
    bool on = false;
    DWORD ab = 0, sb = 0, db = 0, zw = 1;
};
Blend SeeThrough(IDirect3DDevice9* d) {
    Blend b;
    if (!g_waterVS || g_curVS != g_waterVS || g_cfg.waterClarity <= 0.001f || !g_cfg.waterShader) return b;
    IDirect3DSurface9* rt = nullptr;  // the screen's surface only (not a render target of the simulation)
    if (FAILED(d->GetRenderTarget(0, &rt)) || !rt) return b;
    IDirect3DSurface9* bb = nullptr;
    d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    D3DSURFACE_DESC a = {}, c = {};
    rt->GetDesc(&a);
    if (bb) bb->GetDesc(&c), bb->Release();
    rt->Release();
    if (a.Width != c.Width || a.Height != c.Height) return b;
    b.on = true;
    d->GetRenderState(D3DRS_ALPHABLENDENABLE, &b.ab);
    d->GetRenderState(D3DRS_SRCBLEND, &b.sb);
    d->GetRenderState(D3DRS_DESTBLEND, &b.db);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    // [Graphics] WaterShowUnder: no depth from the water, so what is drawn after it under the surface
    // (the eels' and the raft's effects) is not hidden by it
    d->GetRenderState(D3DRS_ZWRITEENABLE, &b.zw);
    if (g_cfg.waterShowUnder) d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    return b;
}
// 0.53: the see-through water draws its colour without depth (so the eels' and the raft's effects under it
// are drawn after it), then its depth alone, pushed back a little (D3DRS_DEPTHBIAS: about a unit near the
// camera, more far away): what is just under the surface still shows, but the sky and cloud domes drawn
// after the water no longer cover it (b52's cloud dome was drawn over all of the water in 0.51-0.52)
// 0.58: the depth pass drew the water a second time with its own shaders: the whole water vertex shader
// (normals, eye and reflection vectors per vertex of a mesh of up to 2048x2048 cells) and the whole water
// pixel shader at full resolution with MSAA, though nothing but its depth is kept. With 0.53 that put about
// 8 ms on the GPU per frame where the water is big (Jungle Valley's river: 75 -> 42 fps on an RTX 3060).
// It now uses a depth-only pair: the same position (wave height from the simulation texture, the patch's
// offset c64, world-view-projection c88..c91, as the water shader computes it) and a pixel shader that
// writes nothing.
const DWORD kDepthVS[] = {
    0xFFFE0300,
    0x0200001F, 0x80000000, 0x900F0000,  // dcl_position0 v0
    0x0200001F, 0x80000005, 0x900F0002,  // dcl_texcoord0 v2
    0x0200001F, 0x90000000, 0xA00F0800,  // dcl_2d s0
    0x0200001F, 0x80000000, 0xE00F0000,  // dcl_position0 o0
    0x05000051, 0xA00F005E, 0x3F000000, 0x3F000000, 0x41200000, 0x41700000,  // def c94, 0.5, 0.5, 10, 15
    0x05000051, 0xA00F005F, 0x00000000, 0x3F000000, 0x3F800000, 0x40000000,  // def c95, 0, 0.5, 1, 2
    0x0300005F, 0x800F0000, 0x90E40002, 0xA0E40800,  // texldl r0, v2, s0
    0x03000005, 0x80010000, 0xA0FF005E, 0x80000000,  // mul r0.x, c94.w, r0.x
    0x03000002, 0x80040000, 0x80000000, 0x90AA0000,  // add r0.z, r0.x, v0.z
    0x03000002, 0x80040000, 0x80AA0000, 0xA0550040,  // add r0.z, r0.z, c64.y
    0x02000001, 0x80030000, 0x90E40000,              // mov r0.xy, v0
    0x02000001, 0x80080000, 0xA0AA005F,              // mov r0.w, c95.z
    0x03000009, 0xE0010000, 0x80E40000, 0xA0E40058,  // dp4 o0.x, r0, c88
    0x03000009, 0xE0020000, 0x80E40000, 0xA0E40059,  // dp4 o0.y, r0, c89
    0x03000009, 0xE0040000, 0x80E40000, 0xA0E4005A,  // dp4 o0.z, r0, c90
    0x03000009, 0xE0080000, 0x80E40000, 0xA0E4005B,  // dp4 o0.w, r0, c91
    0x0000FFFF};
const DWORD kDepthPS[] = {0xFFFF0300, 0x05000051, 0xA00F0000, 0, 0, 0, 0,  // def c0, 0, 0, 0, 0
                          0x02000001, 0x800F0800, 0xA0E40000,                // mov oC0, c0
                          0x0000FFFF};
IDirect3DDevice9* g_depthDev = nullptr;
IDirect3DVertexShader9* g_depthVS = nullptr;
IDirect3DPixelShader9* g_depthPS = nullptr;
void EnsureDepthShaders(IDirect3DDevice9* d);
template <class F>
void DepthPass(IDirect3DDevice9* d, F draw) {
    if (!g_cfg.waterShowUnder) return;
    EnsureDepthShaders(d);
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    const bool cheap = g_depthVS && g_depthPS;
    if (cheap) {
        d->GetVertexShader(&vs);
        d->GetPixelShader(&ps);
        d->SetVertexShader(g_depthVS);
        d->SetPixelShader(g_depthPS);
    }
    DWORD cw = 0, zw = 0, ab = 0, bias = 0;
    d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
    d->GetRenderState(D3DRS_ZWRITEENABLE, &zw);
    d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab);
    d->GetRenderState(D3DRS_DEPTHBIAS, &bias);
    const float b = 0.0015f;
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    d->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_DEPTHBIAS, *reinterpret_cast<const DWORD*>(&b));
    draw();
    if (cheap) {
        d->SetVertexShader(vs);
        d->SetPixelShader(ps);
        if (vs) vs->Release();
        if (ps) ps->Release();
    }
    d->SetRenderState(D3DRS_COLORWRITEENABLE, cw);
    d->SetRenderState(D3DRS_ZWRITEENABLE, zw);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, ab);
    d->SetRenderState(D3DRS_DEPTHBIAS, bias);
}
// 0.61: the depth of a patch as one flat rectangle. Even with the cheap shaders the depth pass drew the whole
// water mesh again: at Water wave detail 8x a patch is a grid of up to 2048x2048 cells, millions of tiny
// triangles rasterised a second time with MSAA, which alone cost 75 -> 53 fps over Jungle Valley's river. The
// hi-res patches are flat rectangles (the waves are added in the vertex shader), so their depth is drawn as two
// triangles over the same area at the patch's base height (pushed back as before; the waves' crests are no more
// than the push). The rectangle comes from the first and last vertex of the draw (the grid's opposite
// corners), read once from the vertex buffer. Where that can't be read the mesh pass is the fallback.
const DWORD kQuadVS[] = {
    0xFFFE0300,
    0x0200001F, 0x80000000, 0x900F0000,  // dcl_position0 v0
    0x0200001F, 0x80000000, 0xE00F0000,  // dcl_position0 o0
    0x05000051, 0xA00F005F, 0x00000000, 0x3F000000, 0x3F800000, 0x40000000,  // def c95, 0, 0.5, 1, 2
    0x02000001, 0x80070000, 0x90E40000,              // mov r0.xyz, v0
    0x03000002, 0x80040000, 0x80AA0000, 0xA0550040,  // add r0.z, r0.z, c64.y
    0x02000001, 0x80080000, 0xA0AA005F,              // mov r0.w, c95.z
    0x03000009, 0xE0010000, 0x80E40000, 0xA0E40058,  // dp4 o0.x, r0, c88
    0x03000009, 0xE0020000, 0x80E40000, 0xA0E40059,  // dp4 o0.y, r0, c89
    0x03000009, 0xE0040000, 0x80E40000, 0xA0E4005A,  // dp4 o0.z, r0, c90
    0x03000009, 0xE0080000, 0x80E40000, 0xA0E4005B,  // dp4 o0.w, r0, c91
    0x0000FFFF};
IDirect3DVertexShader9* g_quadVS = nullptr;
struct PatchRect {
    IDirect3DVertexBuffer9* vb;
    UINT off, stride, mn, nv;
    INT base;
    bool ok;
    float q[4][3];
};
std::vector<PatchRect> g_rects;
void EnsureDepthShaders(IDirect3DDevice9* d) {
    if (d == g_depthDev) return;
    g_depthDev = d, g_depthVS = nullptr, g_depthPS = nullptr, g_quadVS = nullptr;
    g_rects.clear();
    const bool ok = SUCCEEDED(d->CreateVertexShader(kDepthVS, &g_depthVS)) && SUCCEEDED(d->CreatePixelShader(kDepthPS, &g_depthPS));
    const bool quad = SUCCEEDED(d->CreateVertexShader(kQuadVS, &g_quadVS));
    LOG("water: depth pass shaders %s%s", ok ? "made (the see-through water's depth drawn cheaply)" : "NOT made: the water's own shaders draw its depth",
        quad ? ", flat rectangle shader made" : "");
}
// the position of vertex i of stream 0 (the declaration's POSITION, float3/float4), from the buffer
bool ReadPos(IDirect3DVertexBuffer9* vb, UINT at, WORD posOff, float* out) {
    void* p = nullptr;
    if (FAILED(vb->Lock(at + posOff, 12, &p, D3DLOCK_READONLY)) || !p) return false;
    std::memcpy(out, p, 12);
    vb->Unlock();
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}
const PatchRect* RectOf(IDirect3DDevice9* d, INT base, UINT mn, UINT nv) {
    IDirect3DVertexBuffer9* vb = nullptr;
    UINT off = 0, stride = 0;
    if (FAILED(d->GetStreamSource(0, &vb, &off, &stride)) || !vb) return nullptr;
    vb->Release();  // (the game keeps it bound)
    for (const PatchRect& r : g_rects)
        if (r.vb == vb && r.off == off && r.stride == stride && r.base == base && r.mn == mn && r.nv == nv) return r.ok ? &r : nullptr;
    if (g_rects.size() > 64) g_rects.clear();
    PatchRect r = {vb, off, stride, mn, nv, base, false, {}};
    // where the position is in a vertex
    WORD posOff = 0xFFFF;
    IDirect3DVertexDeclaration9* decl = nullptr;
    if (SUCCEEDED(d->GetVertexDeclaration(&decl)) && decl) {
        D3DVERTEXELEMENT9 el[MAXD3DDECLLENGTH + 1];
        UINT n = 0;
        if (SUCCEEDED(decl->GetDeclaration(el, &n)))
            for (UINT i = 0; i < n && el[i].Stream != 0xFF; ++i)
                if (el[i].Stream == 0 && el[i].Usage == D3DDECLUSAGE_POSITION && el[i].UsageIndex == 0 &&
                    (el[i].Type == D3DDECLTYPE_FLOAT3 || el[i].Type == D3DDECLTYPE_FLOAT4))
                    posOff = el[i].Offset;
        decl->Release();
    }
    D3DVERTEXBUFFER_DESC vd = {};
    float a[3], b[3];
    if (posOff != 0xFFFF && nv >= 4 && stride >= 12 && SUCCEEDED(vb->GetDesc(&vd)) && (vd.Pool != D3DPOOL_DEFAULT || !(vd.Usage & D3DUSAGE_WRITEONLY)) &&
        ReadPos(vb, off + static_cast<UINT>(base + static_cast<INT>(mn)) * stride, posOff, a) &&
        ReadPos(vb, off + static_cast<UINT>(base + static_cast<INT>(mn + nv - 1)) * stride, posOff, b)) {
        const float dx = std::fabs(b[0] - a[0]), dy = std::fabs(b[1] - a[1]);
        r.ok = dx > 0.5f && dy > 0.5f && dx < 20000.0f && dy < 20000.0f && std::fabs(b[2] - a[2]) < 0.05f;
        if (r.ok) {
            const float z = a[2];
            const float x0 = std::fmin(a[0], b[0]), x1 = std::fmax(a[0], b[0]), y0 = std::fmin(a[1], b[1]), y1 = std::fmax(a[1], b[1]);
            const float q[4][3] = {{x0, y0, z}, {x1, y0, z}, {x1, y1, z}, {x0, y1, z}};
            std::memcpy(r.q, q, sizeof(q));
        }
    }
    static int logs = 0;
    if (logs++ < 8)
        LOG("water: patch depth %s (%.0f x %.0f units, %u vertices)", r.ok ? "as a flat rectangle" : "from its mesh (corners not readable)",
            r.ok ? r.q[2][0] - r.q[0][0] : 0.0f, r.ok ? r.q[2][1] - r.q[0][1] : 0.0f, nv);
    g_rects.push_back(r);
    return g_rects.back().ok ? &g_rects.back() : nullptr;
}
// true when the depth was drawn as a rectangle (false: draw it from the mesh)
bool QuadDepth(IDirect3DDevice9* d, INT base, UINT mn, UINT nv) {
    if (!g_cfg.waterShowUnder) return true;
    EnsureDepthShaders(d);
    if (!g_quadVS || !g_depthPS) return false;
    const PatchRect* r = RectOf(d, base, mn, nv);
    if (!r) return false;
    IDirect3DVertexBuffer9* vb = nullptr;
    UINT off = 0, stride = 0;
    d->GetStreamSource(0, &vb, &off, &stride);
    IDirect3DVertexDeclaration9* decl = nullptr;
    d->GetVertexDeclaration(&decl);
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    d->GetVertexShader(&vs);
    d->GetPixelShader(&ps);
    DWORD cw = 0, zw = 0, ab = 0, bias = 0, cull = 0;
    d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
    d->GetRenderState(D3DRS_ZWRITEENABLE, &zw);
    d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab);
    d->GetRenderState(D3DRS_DEPTHBIAS, &bias);
    d->GetRenderState(D3DRS_CULLMODE, &cull);
    const float bb = 0.0015f;
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    d->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_DEPTHBIAS, *reinterpret_cast<const DWORD*>(&bb));
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetVertexShader(g_quadVS);
    d->SetPixelShader(g_depthPS);
    d->SetFVF(D3DFVF_XYZ);
    // 0.62.3: under the patch's resting height. The waves dip below it, deepest in the eels' and the raft's own
    // wakes, and the flat depth hid the effects they leave there (0.61-0.62.2). 0.63.1: 25 units under it, not 2.5:
    // the eels' glow under the water still vanished up close (the depth bias pushes the depth back by more far
    // away than near). The depth is only there to keep the sky and cloud domes drawn later off the water, and
    // those are much further away.
    float q[4][3];
    std::memcpy(q, r->q, sizeof(q));
    for (auto& v : q) v[2] -= 25.0f;
    oDPUP(d, D3DPT_TRIANGLEFAN, 2, q, sizeof(float) * 3);
    d->SetStreamSource(0, vb, off, stride);  // (DrawPrimitiveUP unbinds stream 0)
    d->SetVertexDeclaration(decl);
    d->SetVertexShader(vs);
    d->SetPixelShader(ps);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, cw);
    d->SetRenderState(D3DRS_ZWRITEENABLE, zw);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, ab);
    d->SetRenderState(D3DRS_DEPTHBIAS, bias);
    d->SetRenderState(D3DRS_CULLMODE, cull);
    if (vb) vb->Release();
    if (decl) decl->Release();
    if (vs) vs->Release();
    if (ps) ps->Release();
    return true;
}
void Restore(IDirect3DDevice9* d, const Blend& b) {
    if (!b.on) return;
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, b.ab);
    d->SetRenderState(D3DRS_SRCBLEND, b.sb);
    d->SetRenderState(D3DRS_DESTBLEND, b.db);
    d->SetRenderState(D3DRS_ZWRITEENABLE, b.zw);
}
// 0.62.2 [Graphics] WaterShore: where the flat water met the land it ended in a ruler-straight line (the plane
// cutting the bank). After each see-through patch's colour, its flat rectangle is drawn once more with a pass of
// our own (ssao_shaders.h kShoreVS / kShorePS): from the scene's depth (ssao::SceneDepth) it knows how deep the
// bottom is under each pixel, and where that is shallow it draws the scene as it was before the water (copied
// once a frame, before the first water) back over it: the water thins out towards the land along an edge the
// water's texture layer pushes in and out, with a faint foam line. 0.62.0/.1 did this inside the water's own pixel
// shader, and on NVIDIA with DXVK that shader turns solid blue whenever a texture coordinate is computed in it.
IDirect3DDevice9* g_shoreDev = nullptr;
IDirect3DVertexShader9* g_shoreVSh = nullptr;
IDirect3DPixelShader9* g_shorePSh = nullptr;
IDirect3DTexture9* g_bgTex = nullptr;
IDirect3DSurface9* g_bgSurf = nullptr;
UINT g_bgW = 0, g_bgH = 0;
unsigned g_bgFrame = ~0u;
bool g_bgOk = false;
void ShoreRelease() {
    if (g_bgSurf) g_bgSurf->Release();
    if (g_bgTex) g_bgTex->Release();
    g_bgSurf = nullptr, g_bgTex = nullptr, g_bgW = g_bgH = 0, g_bgFrame = ~0u;
}
bool ShoreReady(IDirect3DDevice9* d) {
    if (d != g_shoreDev) {
        g_shoreDev = d, g_shoreVSh = nullptr, g_shorePSh = nullptr, g_bgTex = nullptr, g_bgSurf = nullptr, g_bgW = g_bgH = 0;
        const bool ok = SUCCEEDED(d->CreateVertexShader(reinterpret_cast<const DWORD*>(ssao::kShoreVS_bin), &g_shoreVSh)) &&
                        SUCCEEDED(d->CreatePixelShader(reinterpret_cast<const DWORD*>(ssao::kShorePS_bin), &g_shorePSh));
        LOG("water: shoreline pass %s", ok ? "ready" : "NOT made (shaders refused)");
    }
    return g_shoreVSh && g_shorePSh;
}
// once a frame, before the first see-through water: the scene so far (with MSAA, resolved by the copy)
bool ShoreBackground(IDirect3DDevice9* d, UINT w, UINT h, bool again = false) {
    const unsigned f = ssao::FrameNo();
    if (f == g_bgFrame && !again) return g_bgOk;
    g_bgFrame = f, g_bgOk = false;
    if (g_bgW != w || g_bgH != h || !g_bgSurf) {
        ShoreRelease();
        g_bgFrame = f;
        if (FAILED(d->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &g_bgTex, nullptr)) || !g_bgTex ||
            FAILED(g_bgTex->GetSurfaceLevel(0, &g_bgSurf))) {
            ShoreRelease();
            g_bgFrame = f;
            return false;
        }
        g_bgW = w, g_bgH = h;
    }
    IDirect3DSurface9* rt = nullptr;
    if (FAILED(d->GetRenderTarget(0, &rt)) || !rt) return false;
    g_bgOk = SUCCEEDED(d->StretchRect(rt, nullptr, g_bgSurf, nullptr, D3DTEXF_NONE));
    rt->Release();
    return g_bgOk;
}
// before the water's colour: the scene's depth and colour as they are without the water (once a frame)
IDirect3DTexture9* g_shoreDepth = nullptr;
float g_shoreSize[2] = {};
bool ShorePrepare(IDirect3DDevice9* d, const Blend& b) {
    if (!b.on || !g_cfg.waterShore || !g_cfg.waterShader || !g_cfg.waterShowUnder || !ShoreReady(d)) return false;
    // (without MSAA the depth read is the depth buffer itself: only while the water writes none, WaterShowUnder)
    g_shoreDepth = ssao::SceneDepth(d, true, g_shoreSize);
    return g_shoreDepth && ShoreBackground(d, static_cast<UINT>(g_shoreSize[0]), static_cast<UINT>(g_shoreSize[1]));
}
bool SetHarryConstant(IDirect3DDevice9* d, bool waterSpace, float* eyeOut);
void ShorePass(IDirect3DDevice9* d, INT base, UINT mn, UINT nv) {
    IDirect3DTexture9* depth = g_shoreDepth;
    const float size[2] = {g_shoreSize[0], g_shoreSize[1]};
    const PatchRect* r = RectOf(d, base, mn, nv);
    float vp[8] = {}, eye[4] = {};
    if (!r || FAILED(d->GetVertexShaderConstantF(78, vp, 2)) || FAILED(d->GetVertexShaderConstantF(65, eye, 1))) return;
    // clip z = A * view z + B (the w row is view z): A from the largest of the w row's xyz, B from the rest
    int k = 0;
    for (int i = 1; i < 3; ++i)
        if (std::fabs(vp[4 + i]) > std::fabs(vp[4 + k])) k = i;
    if (std::fabs(vp[4 + k]) < 1e-6f) return;
    const float A = vp[k] / vp[4 + k], B = vp[3] - A * vp[7];
    const float width = g_cfg.waterShoreWidth < 0.1f ? 0.1f : g_cfg.waterShoreWidth;
    const float t = static_cast<float>(std::fmod(Seconds(), 1000.0));
    const float noise = width * 0.4f < 1.0f ? width * 0.4f : 1.0f;
    const float c[16] = {A, B, 1.0f / size[0], 1.0f / size[1], eye[2], 1.0f / width, g_cfg.waterShoreFoam, noise,
                         0.11f, t * 0.013f, t * 0.009f, 0.04f, 0, 1.0f, 0, 0};
    d->SetPixelShaderConstantF(200, c, 4);
    // 0.63.1: the eye from the draw's own matrix (c65 is not the eye: the game leaves it at 0, and the depth under
    // the surface came out on the scale of the water's height above the map's zero: wrong near zero, the debug box)
    float e2[3];
    if (SetHarryConstant(d, true, e2)) {
        const float s1[4] = {e2[2], c[5], c[6], c[7]};
        const float s3[4] = {0, 10.0f, 0, 0};  // (the tuned look: the water was about ten times the eye's height from zero)
        d->SetPixelShaderConstantF(201, s1, 1);
        d->SetPixelShaderConstantF(203, s3, 1);
    }
    // what this pass changes, put back after it
    static const D3DRENDERSTATETYPE kRs[] = {D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_CULLMODE, D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND,
                                             D3DRS_DESTBLEND, D3DRS_BLENDOP, D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_ALPHATESTENABLE,
                                             D3DRS_COLORWRITEENABLE, D3DRS_FOGENABLE, D3DRS_STENCILENABLE, D3DRS_DEPTHBIAS, D3DRS_SRGBWRITEENABLE};
    constexpr int kN = sizeof(kRs) / sizeof(kRs[0]);
    static const D3DSAMPLERSTATETYPE kSs[] = {D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER, D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_SRGBTEXTURE};
    DWORD rs[kN], ss[2][6];
    for (int i = 0; i < kN; ++i) d->GetRenderState(kRs[i], &rs[i]);
    for (int st = 0; st < 2; ++st)
        for (int i = 0; i < 6; ++i) d->GetSamplerState(5 + st, kSs[i], &ss[st][i]);
    IDirect3DBaseTexture9 *t5 = nullptr, *t6 = nullptr;
    d->GetTexture(5, &t5);
    d->GetTexture(6, &t6);
    IDirect3DVertexBuffer9* vb = nullptr;
    UINT off = 0, stride = 0;
    d->GetStreamSource(0, &vb, &off, &stride);
    IDirect3DVertexDeclaration9* decl = nullptr;
    d->GetVertexDeclaration(&decl);
    DWORD fvf = 0;
    d->GetFVF(&fvf);
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    d->GetVertexShader(&vs);
    d->GetPixelShader(&ps);

    d->SetVertexShader(g_shoreVSh);
    d->SetPixelShader(g_shorePSh);
    d->SetFVF(D3DFVF_XYZ);
    d->SetTexture(5, depth);
    d->SetTexture(6, g_bgTex);
    for (int st = 5; st <= 6; ++st) {
        d->SetSamplerState(st, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        d->SetSamplerState(st, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        d->SetSamplerState(st, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        d->SetSamplerState(st, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        d->SetSamplerState(st, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        d->SetSamplerState(st, D3DSAMP_SRGBTEXTURE, 0);
    }
    d->SetRenderState(D3DRS_ZENABLE, TRUE);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    d->SetRenderState(D3DRS_DEPTHBIAS, 0);
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    oDPUP(d, D3DPT_TRIANGLEFAN, 2, r->q, sizeof(float) * 3);

    for (int i = 0; i < kN; ++i) d->SetRenderState(kRs[i], rs[i]);
    for (int st = 0; st < 2; ++st)
        for (int i = 0; i < 6; ++i) d->SetSamplerState(5 + st, kSs[i], ss[st][i]);
    d->SetTexture(5, t5);
    d->SetTexture(6, t6);
    d->SetStreamSource(0, vb, off, stride);
    if (decl) d->SetVertexDeclaration(decl);
    else d->SetFVF(fvf);
    d->SetVertexShader(vs);
    d->SetPixelShader(ps);
    for (IUnknown* u : {static_cast<IUnknown*>(t5), static_cast<IUnknown*>(t6), static_cast<IUnknown*>(vb), static_cast<IUnknown*>(decl),
                        static_cast<IUnknown*>(vs), static_cast<IUnknown*>(ps)})
        if (u) u->Release();
    static int logged = 0;
    if (logged++ == 0) LOG("water: shoreline drawn (%.0fx%.0f, projection A %.4f B %.3f)", size[0], size[1], A, B);
}
// ---- mud (0.63 [Graphics] MudShore): the game's mud and quicksand surfaces, known by their textures
// 4 x 4 inverse (row-major, Gauss-Jordan); false if singular
bool Invert4(const float* m, float* out) {
    double a[4][8];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 8; ++c) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r ? 1.0 : 0.0);
    for (int c = 0; c < 4; ++c) {
        int p = c;
        for (int r = c + 1; r < 4; ++r)
            if (std::fabs(a[r][c]) > std::fabs(a[p][c])) p = r;
        if (std::fabs(a[p][c]) < 1e-12) return false;
        if (p != c)
            for (int k = 0; k < 8; ++k) std::swap(a[p][k], a[c][k]);
        const double iv = 1.0 / a[c][c];
        for (int k = 0; k < 8; ++k) a[c][k] *= iv;
        for (int r = 0; r < 4; ++r)
            if (r != c && a[r][c] != 0.0) {
                const double f = a[r][c];
                for (int k = 0; k < 8; ++k) a[r][k] -= f * a[c][k];
            }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) out[r * 4 + c] = static_cast<float>(a[r][c + 4]);
    return true;
}
// c204 / c205 for the shore and mud passes: where Harry and the eye are (ssao_shaders.h LandAt). The shore pass
// works in the water mesh's own space (kShoreVS passes its vertices on as they are), so for it both are taken
// there: inverse(world-view-projection, c88) * view-projection (c76) * the point. (The same space as the world for
// the game's water and the debug box's ponds as they are now; kept general.) Returns false without an eye.
bool ToWaterSpace(const float* vp, const float* inv, float* p) {
    float clip[4], o[4];
    for (int r = 0; r < 4; ++r) clip[r] = vp[r * 4] * p[0] + vp[r * 4 + 1] * p[1] + vp[r * 4 + 2] * p[2] + vp[r * 4 + 3];
    for (int r = 0; r < 4; ++r) o[r] = inv[r * 4] * clip[0] + inv[r * 4 + 1] * clip[1] + inv[r * 4 + 2] * clip[2] + inv[r * 4 + 3] * clip[3];
    if (std::fabs(o[3]) < 1e-6f) return false;
    p[0] = o[0] / o[3], p[1] = o[1] / o[3], p[2] = o[2] / o[3];
    return true;
}
// The eye of a draw, from its own projection matrix m (clip = m * point): the point that projects to x = y = w = 0
// (rows 0, 1 and 3 of m, solved). In the space m takes points from: the water mesh's for its world-view-projection,
// the world for a view-projection. (The main camera that ssao.cpp keeps can be the mirrored camera of a reflection
// drawn just before; this is the camera of the draw itself.)
bool EyeOf(const float* m, float* eye) {
    const float* r[3] = {m, m + 4, m + 12};
    const double a = r[0][0], b = r[0][1], c = r[0][2], e = r[1][0], f = r[1][1], g = r[1][2], h = r[2][0], i = r[2][1], j = r[2][2];
    const double det = a * (f * j - g * i) - b * (e * j - g * h) + c * (e * i - f * h);
    if (std::fabs(det) < 1e-12) return false;
    const double y0 = -r[0][3], y1 = -r[1][3], y2 = -r[2][3];
    eye[0] = static_cast<float>((y0 * (f * j - g * i) - b * (y1 * j - g * y2) + c * (y1 * i - f * y2)) / det);
    eye[1] = static_cast<float>((a * (y1 * j - g * y2) - y0 * (e * j - g * h) + c * (e * y2 - y1 * h)) / det);
    eye[2] = static_cast<float>((a * (f * y2 - y1 * i) - b * (e * y2 - y1 * h) + y0 * (e * i - f * h)) / det);
    return std::isfinite(eye[0]) && std::isfinite(eye[1]) && std::isfinite(eye[2]);
}
// c204 / c205 for the shore and mud passes: where Harry and the eye are (ssao_shaders.h LandAt). The shore pass
// works in the water mesh's own space (kShoreVS passes its vertices on as they are), so for it Harry is taken
// there: inverse(world-view-projection, c88) * view-projection (c76) * his position, and the eye comes from c88.
// The mud pass works in the world (its view-projection: c32). Returns false without an eye.
bool SetHarryConstant(IDirect3DDevice9* d, bool waterSpace, float* eyeOut) {
    float c[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h >= 0x10000 && !IsBadReadPtr(reinterpret_cast<const void*>(h + 0x870), 12)) {
        std::memcpy(c, reinterpret_cast<const void*>(h + 0x870), 12);
        c[3] = std::isfinite(c[0]) && std::isfinite(c[1]) && std::isfinite(c[2]) ? 1.0f : 0.0f;
    }
    bool eye = false;
    if (waterSpace) {
        float vp[16], wvp[16], inv[16];
        if (SUCCEEDED(d->GetVertexShaderConstantF(76, vp, 4)) && SUCCEEDED(d->GetVertexShaderConstantF(88, wvp, 4)) && Invert4(wvp, inv)) {
            if (c[3] > 0 && !ToWaterSpace(vp, inv, c)) c[3] = 0;
            eye = EyeOf(wvp, c + 4);
        }
    } else {
        float vp[16];
        eye = SUCCEEDED(d->GetVertexShaderConstantF(32, vp, 4)) && EyeOf(vp, c + 4);
    }
    if (!eye) c[3] = 0;  // (no eye: Harry can't be told apart)
    d->SetPixelShaderConstantF(204, c, 2);
    if (eye && eyeOut) std::memcpy(eyeOut, c + 4, 12);
    return eye;
}
bool MudTexture(uint32_t h) {
    switch (h) {
        case 0xF913E49A:  // a_jj_quicksand
        case 0xD2BF754C:  // a_jj_quicksand_no_alpha
        case 0xCE18BCEB:  // a_jj_quicksand_b09
        case 0xC8AA73E8:  // a_aj_mud_wallows
        case 0x82296FEA:  // a_aj_mud_wallows_no_alpha
        case 0x443C6E04:  // a_jj_watermud
        case 0x7F4AABFA:  // db_mud_transition
            return true;
        default:
            return false;
    }
}
// The mud's edge (ssao_shaders.h kMudVS / kMudPS): before a mud surface is drawn, the scene's depth and colour
// without it (the first mud draw of a frame takes them again, as the ground around it has been drawn since the
// water's); after it, the same draw once more with the mud pass. Opaque mud only: the game's own blended edge
// strips (mud_wallows_blend) are left as they are. With MSAA it reads the depth resolve; without, the depth buffer
// itself: then the mud is drawn without writing depth, the pass reads the depth as it was, and the mud's depth is
// written after it by a depth-only draw.
IDirect3DVertexShader9* g_mudVSh = nullptr;
IDirect3DPixelShader9* g_mudPSh = nullptr;
IDirect3DDevice9* g_mudDev = nullptr;
unsigned g_mudFrame = ~0u;
IDirect3DTexture9* g_mudDepth = nullptr;
bool g_mudDepthLater = false;  // no MSAA: the mud's own depth is written after the pass
float g_mudSize[2] = {};
bool MudPrepare(IDirect3DDevice9* d, bool indexed) {
    if (!g_cfg.mudShore) return false;
    IDirect3DBaseTexture9* tex = nullptr;
    d->GetTexture(0, &tex);
    const uint32_t h = textures::HashOf(tex);
    if (tex) tex->Release();
    if (!MudTexture(h) || !ssao::IsBackBufferTarget(d)) return false;
    DWORD ab = 0;
    d->GetRenderState(D3DRS_ALPHABLENDENABLE, &ab);
    IDirect3DVertexShader9* vs = nullptr;
    d->GetVertexShader(&vs);
    if (vs) vs->Release();
    if (!vs) return false;
    // 0.63.1: the blended mud too (some pools are drawn only that way, Flooded Monkey Courtyard's), but not the
    // blended second layer some mud gets on top of its main draw (DrawPrimitive, a lightmap layer: the croc pits of
    // Mama-Oullo Tower): its own vertex layout is not the level's, and the pass drew it in blocks, seams across the mud
    if (ab && !indexed) return false;
    DWORD zw = 0;
    d->GetRenderState(D3DRS_ZWRITEENABLE, &zw);
    if (d != g_mudDev) {
        g_mudDev = d, g_mudVSh = nullptr, g_mudPSh = nullptr, g_mudFrame = ~0u;
        const bool ok = SUCCEEDED(d->CreateVertexShader(reinterpret_cast<const DWORD*>(ssao::kMudVS_bin), &g_mudVSh)) &&
                        SUCCEEDED(d->CreatePixelShader(reinterpret_cast<const DWORD*>(ssao::kMudPS_bin), &g_mudPSh));
        LOG("water: mud edge pass %s", ok ? "ready" : "NOT made (shaders refused)");
    }
    if (!g_mudVSh || !g_mudPSh) return false;
    const bool first = ssao::FrameNo() != g_mudFrame;
    g_mudFrame = ssao::FrameNo();
    g_mudDepth = ssao::SceneDepth(d, true, g_mudSize, false, first);
    g_mudDepthLater = ssao::DepthIsBuffer() && zw;
    return g_mudDepth && ShoreBackground(d, static_cast<UINT>(g_mudSize[0]), static_cast<UINT>(g_mudSize[1]), first);
}
template <class F>
void MudPass(IDirect3DDevice9* d, F draw) {
    auto depthOnly = [&] {  // (no MSAA: the mud was drawn without its depth; whatever happens, it gets it)
        if (!g_mudDepthLater) return;
        DWORD cw = 0;
        d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
        draw();
        d->SetRenderState(D3DRS_COLORWRITEENABLE, cw);
    };
    float vp[8] = {}, cam[3] = {};
    if (FAILED(d->GetVertexShaderConstantF(34, vp, 2))) return depthOnly();
    // clip z = A * view z + B (the w row, c35, is view z)
    int k = 0;
    for (int i = 1; i < 3; ++i)
        if (std::fabs(vp[4 + i]) > std::fabs(vp[4 + k])) k = i;
    if (std::fabs(vp[4 + k]) < 1e-6f) return depthOnly();
    const float A = vp[k] / vp[4 + k], B = vp[3] - A * vp[7];
    const float band = g_cfg.mudShoreWidth < 0.1f ? 0.1f : g_cfg.mudShoreWidth;
    const float c[8] = {A, B, 1.0f / g_mudSize[0], 1.0f / g_mudSize[1], cam[2], 1.0f / band, band * 0.35f, g_cfg.mudShoreDark};
    d->SetPixelShaderConstantF(200, c, 2);
    if (!SetHarryConstant(d, false, cam)) return depthOnly();
    const float m1[4] = {cam[2], c[5], c[6], c[7]};
    d->SetPixelShaderConstantF(201, m1, 1);
    static const D3DRENDERSTATETYPE kRs[] = {D3DRS_ZFUNC, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP,
                                             D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_COLORWRITEENABLE, D3DRS_FOGENABLE,
                                             D3DRS_SRGBWRITEENABLE, D3DRS_DEPTHBIAS};
    constexpr int kN = sizeof(kRs) / sizeof(kRs[0]);
    static const D3DSAMPLERSTATETYPE kSs[] = {D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER, D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_SRGBTEXTURE};
    DWORD rs[kN], ss[2][6];
    for (int i = 0; i < kN; ++i) d->GetRenderState(kRs[i], &rs[i]);
    for (int st = 0; st < 2; ++st)
        for (int i = 0; i < 6; ++i) d->GetSamplerState(5 + st, kSs[i], &ss[st][i]);
    IDirect3DBaseTexture9 *t5 = nullptr, *t6 = nullptr;
    d->GetTexture(5, &t5);
    d->GetTexture(6, &t6);
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    d->GetVertexShader(&vs);
    d->GetPixelShader(&ps);
    d->SetVertexShader(g_mudVSh);
    d->SetPixelShader(g_mudPSh);
    d->SetTexture(5, g_mudDepth);
    d->SetTexture(6, g_bgTex);
    for (int st = 5; st <= 6; ++st) {
        d->SetSamplerState(st, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        d->SetSamplerState(st, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        d->SetSamplerState(st, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        d->SetSamplerState(st, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        d->SetSamplerState(st, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        d->SetSamplerState(st, D3DSAMP_SRGBTEXTURE, 0);
    }
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_DEPTHBIAS, 0);
    draw();
    for (int i = 0; i < kN; ++i) d->SetRenderState(kRs[i], rs[i]);
    for (int st = 0; st < 2; ++st)
        for (int i = 0; i < 6; ++i) d->SetSamplerState(5 + st, kSs[i], ss[st][i]);
    d->SetTexture(5, t5);
    d->SetTexture(6, t6);
    d->SetVertexShader(vs);
    d->SetPixelShader(ps);
    depthOnly();  // the mud's own depth, now that the pass has read the depth buffer without it
    for (IUnknown* u : {static_cast<IUnknown*>(t5), static_cast<IUnknown*>(t6), static_cast<IUnknown*>(vs), static_cast<IUnknown*>(ps)})
        if (u) u->Release();
    static int logged = 0;
    if (logged++ == 0) LOG("water: mud edge drawn (projection A %.4f B %.3f)", A, B);
}
HRESULT STDMETHODCALLTYPE DIP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT base, UINT mn, UINT nv, UINT start, UINT cnt) {
    const bool mud = MudPrepare(d, true);
    DWORD mudZw = TRUE;
    if (mud && g_mudDepthLater) d->GetRenderState(D3DRS_ZWRITEENABLE, &mudZw), d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    BeforeDraw(d);
    void* refl = nullptr;
    IDirect3DQuery9* q = BeginQuery(d, refl);
    const Blend b = SeeThrough(d);
    const bool shore = ShorePrepare(d, b);
    const HRESULT hr = oDIP(d, t, base, mn, nv, start, cnt);
    if (mud && g_mudDepthLater) d->SetRenderState(D3DRS_ZWRITEENABLE, mudZw);
    EndQuery(q, refl);
    if (shore) ShorePass(d, base, mn, nv);
    if (mud) MudPass(d, [&] { oDIP(d, t, base, mn, nv, start, cnt); });
    if (b.on && !QuadDepth(d, base, mn, nv)) DepthPass(d, [&] { oDIP(d, t, base, mn, nv, start, cnt); });
    Restore(d, b);
    return hr;
}
HRESULT STDMETHODCALLTYPE DP_H(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT start, UINT cnt) {
    const bool mud = MudPrepare(d, false);
    DWORD mudZw = TRUE;
    if (mud && g_mudDepthLater) d->GetRenderState(D3DRS_ZWRITEENABLE, &mudZw), d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    BeforeDraw(d);
    void* refl = nullptr;
    IDirect3DQuery9* q = BeginQuery(d, refl);
    const Blend b = SeeThrough(d);
    const HRESULT hr = oDP(d, t, start, cnt);
    if (mud && g_mudDepthLater) d->SetRenderState(D3DRS_ZWRITEENABLE, mudZw);
    EndQuery(q, refl);
    if (mud) MudPass(d, [&] { oDP(d, t, start, cnt); });
    if (b.on) DepthPass(d, [&] { oDP(d, t, start, cnt); });
    Restore(d, b);
    return hr;
}

}  // namespace

// the camera under the water: below the surface of a water patch over it (0.50: whatever Harry is
// doing: wading with the camera pulled down under him counts too). A patch's position is its centre
// (a100's pond: 317,-382, 318 x 221, holds its crocodiles); the surface is its height, and only the
// 40 units under it count (not a cave far below a pond). With no patch known (classic water), while
// Harry dives.
bool DrawingWater() { return g_waterVS && g_curVS == g_waterVS; }
// the surface height of the hi-res water at (x, y), if a patch there was updated in the last seconds (any thread)
bool SurfaceAt(float x, float y, float* z) {
    if (!g_patchLockInit) return false;
    bool found = false;
    EnterCriticalSection(&g_patchLock);
    for (const PatchSeen& p : g_patchesSeen)
        if (std::fabs(x - p.pos[0]) <= p.w / 2 && std::fabs(y - p.pos[1]) <= p.h / 2) {
            *z = p.pos[2], found = true;
            break;
        }
    LeaveCriticalSection(&g_patchLock);
    return found;
}
// a drop landing on the water at (x, y): a ripple of that strength on the patch there (next update)
void QueueDrip(float x, float y, float amp) {
    DripLock();
    g_drips.push_back({x, y, amp});
    LeaveCriticalSection(&g_dripLock);
}
void ReleaseQueries() {
    ShoreRelease();  // (default pool: before a Reset)
    for (OccQ& o : g_occPending) o.q->Release();
    for (IDirect3DQuery9* q : g_occFree) q->Release();
    g_occPending.clear();
    g_occFree.clear();
}

bool CameraUnderwater(const float* cam) {
    // 0.53: not in the underwater levels (Harry's "swimufo", state 111): they have their own look, and the
    // blur made the whole level murky
    {
        const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
        if (h && !IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2) && *reinterpret_cast<const int16_t*>(h + 0x3DC) == 111) return false;
    }
    bool found = false, under = false;
    if (g_patchLockInit) {
        EnterCriticalSection(&g_patchLock);
        for (const PatchSeen& p : g_patchesSeen) {
            if (std::fabs(cam[0] - p.pos[0]) > p.w * 0.5f || std::fabs(cam[1] - p.pos[1]) > p.h * 0.5f) continue;
            found = true;
            if (cam[2] < p.pos[2] - 0.05f && cam[2] > p.pos[2] - 40.0f) under = true;
        }
        LeaveCriticalSection(&g_patchLock);
    }
    if (found) return under;
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (!h || IsBadReadPtr(reinterpret_cast<void*>(h + 0x3DC), 2)) return false;
    const int16_t st = *reinterpret_cast<const int16_t*>(h + 0x3DC);
    return st == 89;
}

void OnDevice(IDirect3DDevice9* dev) {
    g_splashTex = nullptr, g_splashTried = false;  // a new device: made again on its first splash
    if (!g_flowShader || !dev) return;
    patch::DeviceHook(dev, 91, reinterpret_cast<void*>(&CreateVS_H), &oCreateVS);
    patch::DeviceHook(dev, 92, reinterpret_cast<void*>(&SetVS_H), &oSetVS);
    patch::DeviceHook(dev, 65, reinterpret_cast<void*>(&SetTex_H), &oSetTex);
    patch::DeviceHook(dev, 82, reinterpret_cast<void*>(&DIP_H), &oDIP);
    patch::DeviceHook(dev, 81, reinterpret_cast<void*>(&DP_H), &oDP);
    patch::DeviceHook(dev, 83, reinterpret_cast<void*>(&DPUP_H), &oDPUP);
    patch::DeviceHook(dev, 107, reinterpret_cast<void*>(&SetPS_H), &oSetPS);
}

void Probe() {
    // it records from the next wave patch update: said at once, so a probe with no water on screen
    // (or none updating) still shows in the log
    LOG("waterprobe: asked for: it records from the next update of a water surface (hi-res water %s, texture layer %d, "
        "reflection %d, depth fix %d)", HiResOn() ? "on" : "OFF", g_cfg.waterTextureSize, g_cfg.waterReflectionSize, g_cfg.rtDepthFix ? 1 : 0);
    InterlockedExchange(&g_wpArm, 1);
}

void TestRipple(float x, float y, float vx, float vy, int n) {
    g_testReq.x = x, g_testReq.y = y, g_testReq.vx = vx, g_testReq.vy = vy, g_testReq.n = n < 1 ? 1 : n > 16 ? 16 : n;
    InterlockedExchange(&g_testReq.pending, 1);
    LOG("water: test ripple asked for at %.1f %.1f", x, y);
}

void Install() {
    if (g_cfg.waterFix) {
        oUpdate = reinterpret_cast<Update_t>(patch::Detour(kUpdate, "55 8B EC 81 EC 10 01 00 00", reinterpret_cast<void*>(&Update_H)));
        oAddRipple = reinterpret_cast<AddRipple_t>(patch::Detour(kAddRipple, "55 8B EC 83 EC 1C", reinterpret_cast<void*>(&AddRipple_H)));
        oGetRipple = reinterpret_cast<GetRipple_t>(patch::Detour(0x66C8D0, "55 8B EC 83 EC 08", reinterpret_cast<void*>(&GetRipple_H)));
        LOG("water: hi-res water fix %s", oUpdate && oAddRipple ? "hooked" : "NOT hooked (unknown code)");
    }
    const bool bigReflection = g_cfg.waterReflectionSize >= 128 && g_cfg.waterReflectionSize != 512 && g_cfg.rtDepthFix;
    if (g_cfg.waterDetail > 1 || bigReflection)
        oSetup = reinterpret_cast<Setup_t>(patch::Detour(0x6810E0, "55 8B EC 83 EC 14 89 4D FC", reinterpret_cast<void*>(&Setup_H)));
    if (bigReflection && oSetup) {
        // The reflection pass draws with a 512 x 512 viewport whatever the target's size: the render
        // thread's commands that start it (0x69D110), set its target (0x69CF40) and clear it
        // (0x699D20) write 0x200 x 0x200 into the screen table (0x920ED4, entry 0x920EDC) that the
        // viewport comes from (0x69B150). With a bigger target only its top-left 512 x 512 corner was
        // drawn and the water showed the empty rest: no reflection. The six sizes follow the setting.
        const uint32_t size = static_cast<uint32_t>(g_cfg.waterReflectionSize > 4096 ? 4096 : g_cfg.waterReflectionSize);
        struct Site {
            uintptr_t at;
            const char* hex;
            int imm;
        };
        const Site sites[] = {{0x699E17, "C7 45 E4 00 02 00 00", 3}, {0x699E1E, "C7 45 E8 00 02 00 00", 3},
                              {0x69D064, "C7 04 11 00 02 00 00", 3}, {0x69D079, "C7 44 01 04 00 02 00 00", 4},
                              {0x69D360, "C7 04 02 00 02 00 00", 3}, {0x69D376, "C7 44 0A 04 00 02 00 00", 4}};
        int ok = 0;
        for (const Site& st : sites) ok += patch::MatchesHex(st.at, st.hex);
        if (ok == 6) {
            for (const Site& st : sites) patch::Write(st.at + st.imm, &size, 4);
            LOG("water: reflection pass viewport %ux%u (6/6 sites)", static_cast<unsigned>(size), static_cast<unsigned>(size));
        } else {
            g_reflectionKeep512 = true;
            LOG("water: reflection pass viewport sites not as expected (%d/6): reflection stays 512x512", ok);
        }
    }
    if (g_cfg.waterFix && oUpdate) {
        // the water vertex shader: the texture coordinates get the scroll (c66), and a marker constant
        g_vsText = reinterpret_cast<const char*>(0x8FE3D8);
        const size_t at = g_vsText.find("mov o2.zw, v3.zwzw");
        const size_t def = g_vsText.find("def c[VS_SCALE_BIAS_CONSTANTS]");
        if (at != std::string::npos && def != std::string::npos && patch::MatchesHex(0x680F08, "68 D8 E3 8F 00")) {
            // 0.51: o3.zw (unused before) gets the layer's second, larger and shifted coordinates, for
            // WaterLayerMix 3: the pixel shader reads both from the vertex shader, no dependent read
            g_vsText.replace(at, std::strlen("mov o2.zw, v3.zwzw"),
                             "add o2.zw, v3.zwzw, c66.xyxy\nadd r30, v3.zwzw, c66.xyxy\nmad o3.zw, r30.xyxy, c67.yyyy, c67.zwzw");
            g_vsText.insert(def, "def c67, 1234.5, 0.43, 0.31, 0.17\n");
            const uint32_t p = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_vsText.c_str()));
            g_flowShader = patch::Write(0x680F09, &p, 4);
            LOG("water: flowing water stays hi-res (texture scroll in the vertex shader)%s", g_flowShader ? "" : ": NOT patched");
        } else {
            LOG("water: water vertex shader not as expected: flowing water falls back to classic water");
        }
    }
    if (g_cfg.waterFix && g_cfg.waterSplash > 0) {
        static const uintptr_t kRefs[16] = {0x682F8C, 0x682FA4, 0x682FF2, 0x68300A, 0x683058, 0x683070, 0x6830BE, 0x6830D6,
                                            0x683205, 0x683214, 0x683241, 0x683250, 0x68327D, 0x68328C, 0x6832B9, 0x6832C8};
        int ok = 0;
        for (uintptr_t a : kRefs) ok += patch::MatchesHex(a + 2, "78 B5 8A 00") && (patch::MatchesHex(a, "D8 25") || patch::MatchesHex(a, "D8 05"));
        if (ok == 16) oStep = reinterpret_cast<Step_t>(patch::Detour(0x682560, "55 8B EC 81 EC 24 02 00 00", reinterpret_cast<void*>(&Step_H)));
        if (oStep) {
            // x (from H+0x1EC / +0x2AC) and y (H+0x1F0 / +0x2B0) alternate, y first in the wake's quad
            static const bool kIsX[16] = {0, 1, 0, 1, 0, 1, 0, 1, 1, 0, 1, 0, 1, 0, 1, 0};
            for (int i = 0; i < 16; ++i) {
                const uint32_t to = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_splashHalf[kIsX[i] ? 0 : 1]));
                patch::Write(kRefs[i] + 2, &to, 4);
            }
            LOG("water: splashes at least %.2f units across (16/16 sites)", g_cfg.waterSplash);
        } else {
            LOG("water: splash sites not as expected (%d/16): splashes keep the game's size", ok);
        }
    }
    if (g_cfg.waterFix && HiResSimText()) {
        const uint32_t p = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_simText.c_str()));
        const bool ok = patch::Write(0x680E7F, &p, 4) && patch::Write(0x680EA4, &p, 4);
        LOG("water: wave simulation: cells read at their centres, normals in full precision and scale-free%s", ok ? "" : ": NOT patched");
    }
    if (g_cfg.waterShader) {
        // the sun glint's strength goes into the shader text ("GLINT")
        static std::string ps1 = kPS1, ps2 = kPS2;
        // [Graphics] WaterLayerMix: 1 keeps the 0.43 text (the layer's coordinates pushed by the wave
        // normal: on NVIDIA with DXVK the water came out solid blue, the normal's own colour, 0.43-0.49);
        // 0 reads it once (up to 0.42); 2 (default) reads it twice at two fixed scales, with nothing
        // taken from the wave normal and every register written whole
        if (g_cfg.waterLayerMix != 1)
            for (std::string* t : {&ps1, &ps2}) {
                const char* from = "mad r11.xy, r4.xyxy, c34.y, v2.zwzw\n";
                const char* to = "lrp_pp r2, c34.x, r12, r2\n";
                const size_t a0 = t->find(from), a1 = t->find(to);
                if (a0 == std::string::npos || a1 == std::string::npos || a1 <= a0) continue;
                const char* once = "texld_pp r2, v2.zwzw, s2\n";
                const char* twice =
                    "texld_pp r2, v2.zwzw, s2\n"
                    "mad r11, v2.zwzw, c33.xxxx, c35\n"
                    "texld_pp r12, r11, s2\n"
                    "add r13, r12, -r2\n"
                    "mad r14, r13, c34.xxxx, r2\n"
                    "mov r2, r14\n";
                // 3: the same mix as 2 with the second coordinates from the vertex shader (v3.zw)
                const char* vsTwice =
                    "texld_pp r2, v2.zwzw, s2\n"
                    "texld_pp r12, v3.zwzw, s2\n"
                    "add r13, r12, -r2\n"
                    "mad r14, r13, c34.xxxx, r2\n"
                    "mov r2, r14\n";
                const int mix = g_cfg.waterLayerMix == 3 && !g_flowShader ? 0 : g_cfg.waterLayerMix;
                t->replace(a0, a1 + std::strlen(to) - a0, mix == 0 ? once : mix == 3 ? vsTwice : twice);
                if (mix == 3) continue;
                const size_t d = t->find("def c34");
                if (d != std::string::npos) t->insert(d, "def c35, 0.31, 0.17, 0.31, 0.17\n");
            }
        // [Graphics] WaterClarity (0.50): the surface's alpha from its Fresnel term (r4.z: 0 looking straight
        // down, 1 at a glancing angle): 1 - clarity + clarity * fresnel; the draw blends (SeeThrough).
        // 0.52: the waves on top, by the slope of the wave normal (r4.xy, the sine of its tilt) past a
        // threshold the water's constant small ripples stay under, capped by [Graphics] WaterWaveStrength
        // (0.51 added the raw slope x4: ripples are everywhere, so the water came out opaque again).
        // c36 / c37 come from WaterConstants() on every water draw: both apply live.
        for (std::string* t : {&ps1, &ps2}) {
            const size_t at = t->find("mov_pp oC0.w, c8.x\n");
            if (at == std::string::npos) continue;
            t->replace(at, std::strlen("mov_pp oC0.w, c8.x\n"),
                       "mul r15.xy, r4, r4\n"
                       "add r15.x, r15.x, r15.y\n"
                       "rsq r15.y, r15.x\n"
                       "rcp r15.y, r15.y\n"
                       "mad_sat r15.w, r15.y, c36.z, c36.w\n"
                       "mad r15.z, r4.z, c36.y, c36.x\n"
                       "mad_sat oC0.w, r15.w, c37.x, r15.z\n");
        }
        char g[16];
        std::snprintf(g, sizeof(g), "%.3f", g_cfg.waterGlint < 0 ? 0.0f : g_cfg.waterGlint > 1 ? 1.0f : g_cfg.waterGlint);
        for (std::string* t : {&ps1, &ps2}) {
            const size_t at = t->find("GLINT");
            if (at != std::string::npos) t->replace(at, 5, g);
        }
        PatchShader(0x680F23, 0x8FF0A8, ps1.c_str());
        PatchShader(0x680F3E, 0x8FF2D8, ps2.c_str());
        LOG("water: improved hi-res water shader (sun glint, Schlick Fresnel; texture layer %s)", g_cfg.waterLayerMix == 0 ? "read once" : g_cfg.waterLayerMix == 1 ? "read twice, wave-pushed (0.43)" : g_cfg.waterLayerMix == 3 ? (g_flowShader ? "read twice, coordinates from the vertex shader" : "read once (no vertex shader patch)") : "read twice");
    }
}

}  // namespace water
