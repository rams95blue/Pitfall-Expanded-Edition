// Object editor, phase 1 (F1 > Objects): every instance of the current map, with labels in the
// world, teleporting Harry to any of them and moving characters and platforms.
//
// Instances: the level (*(0x91F858)+0x1C) keeps them in a hash map at +0x59C (buckets at +8,
// bucket count at +0xC; node: +8 next, +0xC key = CRC32 of the upper-cased instance name, +0x10
// the instance). ERLevel::FindInstance (0x626A20) looks names up in it. Every instance has
// +4 = its name hash and +0xC = its level; the class comes from the vtable (vtables_gen.h).
//
// Virtuals used (thiscall):
//   +0x88 GetPosition(vec3* out), ret 4. Static instances (area boxes, ladders, ...) answer with
//         the centre of their bounding box (+0x3C min, +0x48 max), others with the translation
//         row of their matrix.
//   +0x180 on characters (IsA 0x6F3930 with EICharacter's type 0x910D30): SetPosition(vec3*, 0,
//         1.0f), as the script native ResetCharacterPosition (0x53DAA0) calls it; that native
//         also clears *(0x917040).
//   +0x11C on platforms (IsA EIGamePlatform's type 0x90F5D0): MoveTo(vec3*, float seconds, unused),
//         ret 0xC, as the script native PlatformMoveTo (0x48F9C0).
//   beasts (enemies and NPCs, IsA 0x90D36C; not EICharacters, and their slot 0x180 plays an
//         animation): moved by writing their matrix's translation row (+0x360).
// Static instances have no setter (their collision is baked into the level): they're copied,
// removed or moved through the map file (mapedit.cpp, "Map file" tab).
//
// Sub-tabs: Selected (teleport, move, duplicate, remove, animation player), Add (palette),
// Map file (save / revert), New maps (u01..u08), Test map (cast, jiggle view).
//
// The game's objects are only touched from the game thread (the input poll calls Tick); the
// menu reads a snapshot and queues actions.
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "../studio/classes_data.h"
#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/vtables_gen.h"
#include "../ui/menu.h"
#include "cinema.h"
#include "jiggle.h"
#include "leveldata.h"
#include "mapedit.h"
#include "postfx.h"
#include "resmod.h"
#include "runway.h"
#include "testscene.h"

namespace levels {
bool InLevel();
void Request(const char* name);
}  // namespace levels
namespace dev { void GoTo(const char* map, const float* pos); }
namespace texpick {
void Panel(bool* armed);
void DrawMarker();
void Request(float x, float y);
}  // namespace texpick

namespace objedit {
namespace {

using Bytes = std::vector<uint8_t>;
enum Kind { kStatic = 0, kCharacter = 1, kPlatform = 2, kCamera = 3, kBeast = 4 };
const char* const kKindName[] = {"static", "character", "platform", "camera", "beast"};

struct Obj {
    uint32_t key = 0;
    uintptr_t inst = 0;
    uint32_t vt = 0;
    std::string cls, name;
    float pos[3] = {};
    bool hasPos = false;
    int kind = kStatic;
    float dist = 0;  // to Harry
    float loadPos[3] = {};  // where it was when the map loaded
    bool cine = false;      // an in-engine cutscene (EICinematic, type 0x90DA34)
    int played = 0;         // times it has played (+0x27C)
    bool hasBox = false;    // static instances: their bounding box (+0x3C min, +0x48 max), when GetPosition is its centre
    float bmin[3] = {}, bmax[3] = {};
};

struct Action {
    enum Type { Teleport, Move, Nudge } type;
    uintptr_t inst;
    float v[3];
};

CRITICAL_SECTION g_cs;
std::vector<Obj> g_objs;  // snapshot (under g_cs)
std::string g_map;
volatile bool g_haveMap = false;  // (read by the overlay without the lock)
uintptr_t g_harry = 0;
float g_harryPos[3] = {};
bool g_harryOk = false;
std::vector<Action> g_actions;  // queued (under g_cs)
volatile DWORD g_wantTick = 0;  // the tab or the labels want fresh data
bool g_labels = false, g_labelsClosed = false, g_hideCams = true;
// 0.63.1: what the labels say, which kinds are listed, boxes, the memory view, the texture picker
int g_labelInfo = 1;  // 0 name, 1 + class, 2 + distance, 3 everything
bool g_showKind[5] = {true, true, true, true, true};  // static, character, platform, camera (g_hideCams), beast
bool g_boxes = false, g_selBox = true, g_memView = false, g_pickArmed = false, g_pickTab = false;
int g_memSize = 0x100;
float g_labelRange = 60.0f;
uintptr_t g_sel = 0;
float g_moveDur = 0.0f;
float g_step = 1.0f;
float g_edit[3] = {};
uintptr_t g_editFor = 0;
char g_filter[48] = "";
std::unordered_map<uint32_t, std::string> g_names;  // key -> guessed name (game thread)
uint32_t g_levelHash = 0;
std::map<uint32_t, mapedit::Vec3> g_loadPos;  // per map (game thread; copied into the snapshot)
std::map<uint32_t, mapedit::Vec3> g_movedTo;  // editor moves since the map loaded (under g_cs)
std::vector<std::function<void()>> g_calls;   // queued for the game thread (under g_cs)

const uint32_t kTypeCharacter = 0x910D30, kTypePlatform = 0x90F5D0, kTypeBeast = 0x90D36C, kTypeCinematic = 0x90DA34;

uint32_t Crc32Upper(const char* s) {
    uint32_t c = 0xFFFFFFFFu;
    for (; *s; ++s) {
        c ^= static_cast<uint8_t>(std::toupper(static_cast<unsigned char>(*s)));
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

bool Readable(uintptr_t p, size_t n) { return p >= 0x10000 && p < 0x80000000u && !IsBadReadPtr(reinterpret_cast<const void*>(p), n); }
bool InText(uintptr_t f) { return f >= 0x401000 && f < 0x860000; }
uintptr_t Virt(uintptr_t inst, unsigned off) {
    if (!Readable(inst, 4)) return 0;
    const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(inst);
    if (!Readable(vt + off, 4)) return 0;
    const uintptr_t f = *reinterpret_cast<const uintptr_t*>(vt + off);
    return InText(f) ? f : 0;
}

bool IsA(uintptr_t inst, uint32_t type) {
    using F = void*(__thiscall*)(void*, uint32_t);
    return reinterpret_cast<F>(0x6F3930)(reinterpret_cast<void*>(inst), type) != nullptr;
}

bool GetPos(uintptr_t inst, float* out) {
    const uintptr_t f = Virt(inst, 0x88);
    if (!f) return false;
    float v[4] = {};
    using F = void(__thiscall*)(void*, float*);
    reinterpret_cast<F>(f)(reinterpret_cast<void*>(inst), v);
    if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) return false;
    std::memcpy(out, v, 12);
    return true;
}

const char* ClassName(uint32_t vt) {
    // seen in the gym but not in the generated table
    switch (vt) {
        case 0x8A1CF0: return "EIWallTucoTuco";
        case 0x896C10: return "EIShaman";
        case 0x88A668: return "EIMole";  // only in s58b / 0 - Lonnie (and ptfextended)
        default: break;
    }
    if (const char* c = vtables::ClassOf(vt)) return c;
    // the classes the game registers (tools/re, also the level studio's): their main vtables
    for (unsigned i = 0; i < studio::kClassCount; ++i)
        if (studio::kClasses[i].vtable == vt) return studio::kClasses[i].name;
    return nullptr;
}

// 0.63.1: what the common classes are in the game (tooltips in the list and the Selected panel)
const char* ClassInfo(const std::string& c) {
    static const struct { const char* cls; const char* what; } k[] = {
        {"EIHarry", "Harry, the player."},
        {"EIPlayerStart", "Where Harry starts the map (or arrives from another one)."},
        {"EISavePoint", "A save spot (the Shaman's)."},
        {"EIAreaBox", "A trigger volume: the map's scripts react when something enters or leaves it."},
        {"EIDangerZone", "An area that hurts Harry while he is in it."},
        {"EIMarker", "A named point the map's scripts use (spawns, targets, paths)."},
        {"EIGamePlatform", "A platform that moves (lifts, rafts, falling floors). Moves live."},
        {"EIAnimPlatform", "A platform moved by an animation."},
        {"EIPlatform", "A platform."},
        {"EIHavokPlatform", "A physics-driven platform (Havok)."},
        {"EILadder", "A ladder or climbable wall."},
        {"EILever", "A lever Harry can pull."},
        {"EIUseable", "Something Harry can use (press the action button near it)."},
        {"EIGrabable", "Something Harry can grab and carry."},
        {"EIBreakable", "Something that breaks when hit."},
        {"EITreasureIdol", "A treasure idol to collect."},
        {"EIWaterPatch", "A body of water: its surface and swimming area."},
        {"EIWaterType", "Settings for a kind of water."},
        {"EIWavePatch", "A patch of moving waves on the water."},
        {"EIQuicksandPatch", "Quicksand or mud Harry sinks into."},
        {"EIWell", "A well."},
        {"EICharacter", "A character (scripted, moved by SetPosition)."},
        {"EINPCBeast", "A non-player creature that is not hostile."},
        {"EINative", "A native (villager)."},
        {"EIExplorer", "An explorer (NPC)."},
        {"EIShaman", "The Shaman."},
        {"EIStClair", "St. Claire."},
        {"EIHenchman", "One of St. Claire's henchmen."},
        {"EIMole", "Lonnie the mole (Mole's dig site)."},
        {"EICrocs", "Crocodiles."},
        {"EIPiranha", "Piranhas."},
        {"EIElectricEel", "Electric eels."},
        {"EIScorps", "Scorpions."},
        {"EIBats", "Bats."},
        {"EIPenguins", "Penguins."},
        {"EIPorcupine", "A porcupine."},
        {"EIHowlerMonkey", "A howler monkey."},
        {"EISwingMonkey", "A monkey that swings on vines."},
        {"EIYoYoMonkey", "A monkey that drops on a rope."},
        {"EITucoTuco", "Tuco-tucos (the burrowing rodents)."},
        {"EIWallTucoTuco", "A tuco-tuco that pops out of a wall."},
        {"EIAmbientTucoTuco", "Ambient tuco-tucos (scenery)."},
        {"EIAmbientBeast", "Ambient wildlife (scenery)."},
        {"EIButterfly", "Butterflies (scenery)."},
        {"EIPlant", "A plant that reacts to Harry."},
        {"EIPlantNox", "A poisonous plant."},
        {"EISupai", "A Supai warrior."},
        {"EIPusca", "Pusca (boss)."},
        {"EIPuscaMinion", "One of Pusca's minions."},
        {"EIPitMonster", "The pit monster."},
        {"EISnowBowler", "A snow bowler (throws snowballs)."},
        {"EISnowScarab", "A snow scarab."},
        {"EISpinja", "A spinja (spinning enemy)."},
        {"EIBushNinja", "A bush ninja (hides in bushes)."},
        {"EIProjectileGen", "Launches projectiles (darts, rocks) on a timer."},
        {"EIProjectile", "A projectile."},
        {"EIHavokRope", "A physics rope."},
        {"EIHavokVine", "A physics vine Harry can swing on."},
        {"EIHavokRigidBody", "A physics object (Havok rigid body)."},
        {"EIPitfallRigidBody", "A physics object."},
        {"EIHavokCloth", "A physics cloth (flags, banners)."},
        {"EIPitfallCloth", "A cloth."},
        {"EIHavokPhantom", "An invisible physics trigger."},
        {"EIConstraintTether", "A physics tether between two objects."},
        {"EIParticleEmitSurface", "A particle emitter on a surface (mist, splashes)."},
        {"EIParticleEmitSpline", "A particle emitter along a path."},
        {"EIParticleEmitDanger", "A particle effect that hurts (steam, fire)."},
        {"EIParticleEmitLimpet", "A particle emitter attached to something."},
        {"EILightRay", "A light shaft (scenery)."},
        {"EILightbeam", "A light beam (puzzles)."},
        {"EISun", "The map's sun."},
        {"EIShadowSpot", "A blob shadow."},
        {"EIDynamicModel", "A model that can be moved or animated by scripts."},
        {"EIScriptAnim", "An object animated by the map's scripts."},
        {"EIProxAnimObj", "An object that plays an animation when Harry comes near."},
        {"EIWebEffector", "A spider web."},
        {"EICinematic", "An in-engine cutscene."},
        {"EIAnimLod", "A model with distance levels of detail."},
        {"EICoverObject", "Cover for enemies."},
        {"EIGassregion", "A gas area."},
    };
    for (const auto& e : k)
        if (c == e.cls) return e.what;
    if (c.compare(0, 8, "EICamera") == 0) return "A camera: how the view follows Harry in an area (the map switches between them).";
    if (c.compare(0, 8, "EIGames") == 0) return "Part of a native game (the villages' minigames).";
    if (c.compare(0, 8, "EIPlayer") == 0) return "A form Harry can be played as.";
    if (c.compare(0, 11, "EIEvilHarry") == 0) return "Evil Harry (boss).";
    return nullptr;
}

// Instance names are only stored as hashes. Exported names follow "<Class><nn>" (GamePlatform03,
// Ladder01, WallTucoTuco01), so try that first, then a few names seen in scripts.
std::string GuessName(uint32_t key, const char* cls) {
    auto it = g_names.find(key);
    if (it != g_names.end()) return it->second;
    static bool castNamed = false;  // the test map's cast ("EE_<name>")
    if (!castNamed && testscene::Ready()) {
        castNamed = true;
        for (const auto& c : testscene::Cast()) g_names[Crc32Upper(c.name.c_str())] = c.name;
        it = g_names.find(key);
        if (it != g_names.end()) return it->second;
    }
    char buf[64];
    auto tryBase = [&](const char* base) -> bool {
        if (Crc32Upper(base) == key) { lstrcpynA(buf, base, sizeof(buf)); return true; }
        for (int i = 0; i < 100; ++i) {
            std::snprintf(buf, sizeof(buf), "%s%02d", base, i);
            if (Crc32Upper(buf) == key) return true;
            if (i >= 10) continue;
            std::snprintf(buf, sizeof(buf), "%s%d", base, i);
            if (Crc32Upper(buf) == key) return true;
        }
        return false;
    };
    static const char* const kExtra[] = {"Harry", "BasicScorp", "Scorp", "Camera", "Cam", "Vine", "Platform", "Trigger",
                                         "Start", "Spawn", "Water", "Sun", "Rope", "Crate", "Box"};
    std::string r;
    if (cls && std::strncmp(cls, "EI", 2) == 0 && tryBase(cls + 2)) r = buf;
    for (size_t i = 0; r.empty() && i < sizeof(kExtra) / sizeof(kExtra[0]); ++i)
        if (tryBase(kExtra[i])) r = buf;
    if (r.empty() && !cls) {  // unknown class: every known class name
        for (const auto& e : vtables::kInstanceClasses)
            if (std::strncmp(e.name, "EI", 2) == 0 && tryBase(e.name + 2)) { r = buf; break; }
    }
    if (r.empty()) {  // "Plant #F349": the class and the end of the hash
        const char* base = cls ? (std::strncmp(cls, "EI", 2) == 0 ? cls + 2 : cls) : "?";
        std::snprintf(buf, sizeof(buf), "%s #%04X", base, static_cast<unsigned>(key & 0xFFFF));
        r = buf;
    }
    g_names[key] = r;
    return r;
}

std::string CurrentMap() {
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (!Readable(mgr + 0x1C, 4)) return "";
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(mgr + 0x1C);
    if (!Readable(lvl + 4, 4)) return "";
    const uintptr_t nm = *reinterpret_cast<const uintptr_t*>(lvl + 4);
    char b[32] = {};
    if (Readable(nm, 1)) lstrcpynA(b, reinterpret_cast<const char*>(nm), sizeof(b));
    return b;
}

void Enumerate(std::vector<Obj>& out) {
    out.clear();
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (!Readable(mgr + 0x1C, 4)) return;
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(mgr + 0x1C);
    if (!Readable(lvl + 0x59C, 0x14)) return;
    const uintptr_t buckets = *reinterpret_cast<const uintptr_t*>(lvl + 0x59C + 8);
    const uint32_t count = *reinterpret_cast<const uint32_t*>(lvl + 0x59C + 0xC);
    if (count == 0 || count > 65536 || !Readable(buckets, count * 4)) return;
    for (uint32_t b = 0; b < count && out.size() < 8192; ++b) {
        uintptr_t e = reinterpret_cast<const uintptr_t*>(buckets)[b];
        for (int guard = 0; e && guard < 4096; ++guard) {
            if (!Readable(e, 0x14)) break;
            Obj o;
            o.key = *reinterpret_cast<const uint32_t*>(e + 0xC);
            o.inst = *reinterpret_cast<const uintptr_t*>(e + 0x10);
            e = *reinterpret_cast<const uintptr_t*>(e + 8);
            if (!Readable(o.inst, 0x10)) continue;
            o.vt = *reinterpret_cast<const uint32_t*>(o.inst);
            if (!Readable(o.vt, 0x200)) continue;
            const char* c = ClassName(o.vt);
            if (c) o.cls = c;
            else {
                char b2[16];
                std::snprintf(b2, sizeof(b2), "vt %06X", static_cast<unsigned>(o.vt));
                o.cls = b2;
            }
            o.name = GuessName(o.key, c);
            o.hasPos = GetPos(o.inst, o.pos);
            if (o.hasPos && Readable(o.inst + 0x3C, 24)) {  // (static instances: GetPosition answers the box's centre)
                const float* b = reinterpret_cast<const float*>(o.inst + 0x3C);
                bool ok = true;
                for (int i = 0; i < 3 && ok; ++i)
                    ok = std::isfinite(b[i]) && std::isfinite(b[i + 3]) && b[i] <= b[i + 3] && b[i + 3] - b[i] < 5000.0f &&
                         std::fabs((b[i] + b[i + 3]) * 0.5f - o.pos[i]) < 0.01f;
                if (ok) o.hasBox = true, std::memcpy(o.bmin, b, 12), std::memcpy(o.bmax, b + 3, 12);
            }
            if (c && std::strncmp(c, "EICamera", 8) == 0) o.kind = kCamera;
            else if (IsA(o.inst, kTypeCharacter)) o.kind = kCharacter;
            else if (IsA(o.inst, kTypePlatform)) o.kind = kPlatform;
            else if (IsA(o.inst, kTypeBeast)) o.kind = kBeast;
            if (IsA(o.inst, kTypeCinematic)) {
                o.cine = true;
                o.played = Readable(o.inst + 0x27C, 4) ? *reinterpret_cast<const int*>(o.inst + 0x27C) : 0;
            }
            out.push_back(std::move(o));
        }
    }
}

void SetCharacterPos(uintptr_t inst, const float* p) {
    const uintptr_t f = Virt(inst, 0x180);
    if (!f) return;
    float v[4] = {p[0], p[1], p[2], 0};
    using F = void(__thiscall*)(void*, float*, int, float);
    reinterpret_cast<F>(f)(reinterpret_cast<void*>(inst), v, 0, 1.0f);
    *reinterpret_cast<volatile uint32_t*>(0x917040) = 0;
}

void PlatformMoveTo(uintptr_t inst, const float* p, float seconds) {
    const uintptr_t f = Virt(inst, 0x11C);
    if (!f) return;
    float v[4] = {p[0], p[1], p[2], 0};
    using F = void(__thiscall*)(void*, float*, float, int);
    reinterpret_cast<F>(f)(reinterpret_cast<void*>(inst), v, seconds, 0);
}

// still in the level? (the snapshot may be a frame old)
bool Alive(uintptr_t inst, const std::vector<Obj>& now) {
    for (const Obj& o : now)
        if (o.inst == inst) return true;
    return false;
}

void Run(const Action& a, const std::vector<Obj>& now) {
    const uintptr_t harry = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    switch (a.type) {
        case Action::Teleport:
            if (Readable(harry, 0x10) && IsA(harry, kTypeCharacter)) {
                SetCharacterPos(harry, a.v);
                LOG("objedit: Harry -> (%.1f, %.1f, %.1f)", a.v[0], a.v[1], a.v[2]);
            }
            break;
        case Action::Move:
        case Action::Nudge: {
            if (!Alive(a.inst, now)) break;
            float p[3] = {a.v[0], a.v[1], a.v[2]};
            if (a.type == Action::Nudge) {
                float cur[3];
                if (!GetPos(a.inst, cur)) break;
                for (int i = 0; i < 3; ++i) p[i] = cur[i] + a.v[i];
            }
            if (IsA(a.inst, kTypeCharacter)) SetCharacterPos(a.inst, p);
            else if (IsA(a.inst, kTypePlatform)) PlatformMoveTo(a.inst, p, g_moveDur);
            else if (IsA(a.inst, kTypeBeast)) std::memcpy(reinterpret_cast<void*>(a.inst + 0x360), p, 12);  // matrix +0x330, row 3
            else break;
            {
                const uint32_t key = *reinterpret_cast<const uint32_t*>(a.inst + 4);
                mapedit::Vec3 v{{p[0], p[1], p[2]}};
                EnterCriticalSection(&g_cs);
                g_movedTo[key] = v;
                LeaveCriticalSection(&g_cs);
            }
            LOG("objedit: %08X -> (%.1f, %.1f, %.1f)", static_cast<unsigned>(a.inst), p[0], p[1], p[2]);
            break;
        }
    }
}

void Queue(Action::Type t, uintptr_t inst, const float* v) {
    Action a{t, inst, {v[0], v[1], v[2]}};
    EnterCriticalSection(&g_cs);
    g_actions.push_back(a);
    LeaveCriticalSection(&g_cs);
}

std::string ListText(const std::vector<Obj>& objs, const std::string& map) {
    std::string s = "; instances of " + map + "\r\n; name, class, kind, hash, x, y, z\r\n";
    char b[256];
    for (const Obj& o : objs) {
        std::snprintf(b, sizeof(b), "%s, %s, %s, %08X, %.2f, %.2f, %.2f\r\n", o.name.c_str(), o.cls.c_str(), kKindName[o.kind],
                      static_cast<unsigned>(o.key), o.pos[0], o.pos[1], o.pos[2]);
        s += b;
    }
    return s;
}

// ---------------------------------------------------------------- UI (render thread)
void DrawLabels(const std::vector<Obj>& objs, bool interactive) {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();  // under the menu window
    const float sc = ImGui::GetFontSize() / 13.0f;
    const ImVec2 m = ImGui::GetMousePos();
    struct Mark { const Obj* o; float x, y, d; };
    std::vector<Mark> marks;
    for (const Obj& o : objs) {
        if (!o.hasPos || (g_hideCams && o.kind == kCamera) || !g_showKind[o.kind]) continue;
        Mark k{&o, 0, 0, 0};
        if (postfx::WorldToScreen(o.pos, &k.x, &k.y, &k.d) && k.d <= g_labelRange) marks.push_back(k);
    }
    // nearest first: they get their names when labels would overlap
    std::sort(marks.begin(), marks.end(), [](const Mark& a, const Mark& b) {
        if ((a.o->inst == g_sel) != (b.o->inst == g_sel)) return a.o->inst == g_sel;
        return a.d < b.d;
    });
    float bestD = 18 * sc;
    uintptr_t best = 0;
    std::vector<ImVec4> used;  // label rectangles drawn so far
    for (const Mark& k : marks) {
        const Obj& o = *k.o;
        const bool sel = o.inst == g_sel;
        const float md = std::hypot(m.x - k.x, m.y - k.y);
        if (md < bestD) bestD = md, best = o.inst;
        const ImU32 col = sel ? IM_COL32(255, 230, 60, 255)
                        : (o.kind == kCharacter || o.kind == kBeast) ? IM_COL32(255, 120, 110, 230)
                        : o.kind == kPlatform  ? IM_COL32(110, 200, 255, 230)
                        : o.kind == kCamera    ? IM_COL32(170, 170, 170, 200)
                                               : IM_COL32(150, 255, 150, 220);
        dl->AddCircleFilled(ImVec2(k.x, k.y), (sel ? 5.0f : 3.5f) * sc, col, 10);
        if (sel) dl->AddCircle(ImVec2(k.x, k.y), 11 * sc, col, 20, 2 * sc);
        std::string text = o.name;
        char ex[96];
        if (g_labelInfo >= 1) text += "  " + o.cls;
        if (g_labelInfo >= 2 && o.dist < 1e8f) std::snprintf(ex, sizeof(ex), "  %.1f", o.dist), text += ex;
        if (g_labelInfo >= 3) {
            std::snprintf(ex, sizeof(ex), "\n%s  %08X  (%.1f, %.1f, %.1f)", kKindName[o.kind], static_cast<unsigned>(o.key), o.pos[0], o.pos[1], o.pos[2]);
            text += ex;
            if (o.cine) std::snprintf(ex, sizeof(ex), "  played %d", o.played), text += ex;
            const float mv = std::sqrt((o.pos[0] - o.loadPos[0]) * (o.pos[0] - o.loadPos[0]) + (o.pos[1] - o.loadPos[1]) * (o.pos[1] - o.loadPos[1]) +
                                       (o.pos[2] - o.loadPos[2]) * (o.pos[2] - o.loadPos[2]));
            if (mv > 0.05f) std::snprintf(ex, sizeof(ex), "  moved %.1f", mv), text += ex;
        }
        const char* t = text.c_str();
        const ImVec2 ts = ImGui::CalcTextSize(t);
        const ImVec4 r(k.x + 7 * sc - 2, k.y - ts.y * 0.5f - 1, k.x + 7 * sc + ts.x + 2, k.y + ts.y * 0.5f + 1);
        bool overlap = false;
        for (const ImVec4& u : used)
            if (r.x < u.z && u.x < r.z && r.y < u.w && u.y < r.w) { overlap = true; break; }
        if (overlap && !sel && md > 12 * sc) continue;
        used.push_back(r);
        dl->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.z, r.w), IM_COL32(0, 0, 0, 150), 3);
        dl->AddText(ImVec2(r.x + 2, r.y + 1), col, t);
    }
    if (interactive && best && !g_pickArmed && !(g_pickTab && ImGui::GetIO().KeyCtrl) && ImGui::IsMouseClicked(0) &&
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !ImGui::IsAnyItemActive())
        g_sel = best;
}

// a box's 12 edges on the picture (edges with an end behind the camera are left out)
void DrawBox(const float* mn, const float* mx, ImU32 col, float thick) {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImVec2 c[8];
    bool ok[8];
    for (int i = 0; i < 8; ++i) {
        const float p[3] = {(i & 1) ? mx[0] : mn[0], (i & 2) ? mx[1] : mn[1], (i & 4) ? mx[2] : mn[2]};
        float d;
        ok[i] = postfx::WorldToScreen(p, &c[i].x, &c[i].y, &d);
    }
    static const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const auto& k : e)
        if (ok[k[0]] && ok[k[1]]) dl->AddLine(c[k[0]], c[k[1]], col, thick);
}
void DrawBoxes(const std::vector<Obj>& objs) {
    for (const Obj& o : objs) {
        const bool sel = o.inst == g_sel;
        if (!o.hasBox || (!sel && (!g_boxes || o.dist > g_labelRange || !g_showKind[o.kind] || (g_hideCams && o.kind == kCamera)))) continue;
        if (sel && !g_selBox && !g_boxes) continue;
        DrawBox(o.bmin, o.bmax, sel ? IM_COL32(255, 230, 60, 255) : o.cls == "EIAreaBox" ? IM_COL32(255, 160, 60, 170) : IM_COL32(150, 255, 150, 140),
                sel ? 2.0f : 1.0f);
    }
}

// the instance's memory, live (render thread: read only, every row checked first)
void MemView(uintptr_t inst) {
    ImGui::SetNextItemWidth(160);
    ImGui::SliderInt("Bytes", &g_memSize, 0x40, 0x1000, "0x%X", ImGuiSliderFlags_Logarithmic);
    g_memSize = (g_memSize + 15) & ~15;
    ImGui::SameLine();
    char a[16];
    std::snprintf(a, sizeof(a), "%08X", static_cast<unsigned>(inst));
    if (ImGui::Button("Copy address")) ImGui::SetClipboardText(a);
    ImGui::TextDisabled("Hover a row for its values as floats and integers. Live: it changes as the game runs.");
    if (!ImGui::BeginChild("mem", ImVec2(0, 220), ImGuiChildFlags_Borders)) {
        ImGui::EndChild();
        return;
    }
    ImGuiListClipper clip;
    clip.Begin(g_memSize / 16);
    while (clip.Step())
        for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
            const uintptr_t at = inst + static_cast<uintptr_t>(r) * 16;
            if (!Readable(at, 16)) {
                ImGui::TextDisabled("+%03X  (not readable)", r * 16);
                continue;
            }
            const uint8_t* b = reinterpret_cast<const uint8_t*>(at);
            char line[96];
            int n = std::snprintf(line, sizeof(line), "+%03X ", r * 16);
            for (int i = 0; i < 16; ++i) n += std::snprintf(line + n, sizeof(line) - n, "%s%02X", (i & 3) ? "" : " ", b[i]);
            ImGui::TextUnformatted(line);
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                for (int i = 0; i < 4; ++i) {
                    float f;
                    uint32_t u;
                    std::memcpy(&f, b + i * 4, 4);
                    std::memcpy(&u, b + i * 4, 4);
                    const char* cn = ClassName(u);
                    ImGui::Text("+%03X  float %-12g  int %-11d  %08X%s%s", r * 16 + i * 4, f, static_cast<int>(u), u, cn ? "  vtable of " : "", cn ? cn : "");
                }
                ImGui::EndTooltip();
            }
        }
    ImGui::EndChild();
}

// ---------------------------------------------------------------- animation debugger
// A character's animation controller is at +0xB4 (EAnimController: +0x18 skeleton, +0x2C its
// channels, a tree: node +0 left, +4 right, +0x18 handle, +0x1C channel; channel +0x78 the
// animation resource, whose +0xC is its hash). SetAnim (0x61CAD0, thiscall(handle, animHash), ret 8)
// points a channel at another animation, as the beasts' setup does for every state. "Play" points
// every channel at the chosen animation, so whatever state the character is in, that's what plays;
// "Restore" puts the originals back.
struct AnimList {
    uint32_t level = 0;
    std::vector<std::pair<std::string, uint32_t>> anims;  // name, hash
};
AnimList g_animList;
char g_animFilter[48] = "";
int g_animPick = -1;
std::map<uintptr_t, std::vector<std::pair<uint32_t, uint32_t>>> g_animSaved;  // inst -> (handle, hash)
std::string g_animMsg;

void Channels(uintptr_t node, std::vector<std::pair<uint32_t, uintptr_t>>& out, int depth) {
    if (!node || depth > 64 || !Readable(node, 0x20) || out.size() > 1024) return;
    Channels(*reinterpret_cast<const uintptr_t*>(node), out, depth + 1);
    out.push_back({*reinterpret_cast<const uint32_t*>(node + 0x18), *reinterpret_cast<const uintptr_t*>(node + 0x1C)});
    Channels(*reinterpret_cast<const uintptr_t*>(node + 4), out, depth + 1);
}

// game thread
void PlayAnim(uintptr_t inst, uint32_t anim, bool restore) {
    if (!Readable(inst, 0x100)) return;
    const uintptr_t ctl = inst + 0xB4;
    if (!Readable(ctl + 0x2C, 0x10) || !Readable(*reinterpret_cast<const uintptr_t*>(ctl + 0x18), 4)) return;
    std::vector<std::pair<uint32_t, uintptr_t>> ch;
    Channels(*reinterpret_cast<const uintptr_t*>(ctl + 0x2C + 8), ch, 0);
    using SetAnim_t = void(__thiscall*)(void*, uint32_t, uint32_t);
    const auto SetAnim = reinterpret_cast<SetAnim_t>(0x61CAD0);
    if (restore) {
        auto it = g_animSaved.find(inst);
        if (it == g_animSaved.end()) return;
        for (auto& hv : it->second) SetAnim(reinterpret_cast<void*>(ctl), hv.first, hv.second);
        g_animSaved.erase(it);
        return;
    }
    if (!g_animSaved.count(inst)) {
        auto& v = g_animSaved[inst];
        for (auto& c : ch) {
            const uintptr_t res = Readable(c.second + 0x78, 4) ? *reinterpret_cast<const uintptr_t*>(c.second + 0x78) : 0;
            if (Readable(res + 0xC, 4)) v.push_back({c.first, *reinterpret_cast<const uint32_t*>(res + 0xC)});
        }
    }
    for (auto& c : ch) SetAnim(reinterpret_cast<void*>(ctl), c.first, anim);
    LOG("objedit: %08X plays animation %08X on %u channels", static_cast<unsigned>(inst), static_cast<unsigned>(anim), static_cast<unsigned>(ch.size()));
}

// Cut content brought back (ptfextended): the mole stood in his bind pose. In s58b his level's script
// gave him his animation ("mole_setup": SetIdleAnim) and that script isn't in other levels, so every
// channel of his is pointed at his own throw ("themoleanimthrow"), as the animation player does.
// the cut mole as an enemy (0.48): the unused Sled Run's scripts aimed him with SetBeastTarget (7:49,
// 0x422C30: the beast's +0x37C, through 0x4189B0, which also registers the beast with its target) and
// SetBeastShotAccuracy (+0x644), then played his throw. Here his target is Harry, and while Harry is
// within 35 units he throws every few seconds (his throw animation, "themoleanimthrow").
std::vector<uintptr_t> g_moles;
// the throw lands about a second after it starts: Harry is hurt if he's still near where it was aimed
// (HarryDamage, 6:278 0x4EA730: Harry's vf +0xC8 (amount, Harry, the source, a zero vector, 1, 0)).
// The dynamite itself isn't drawn yet: what spawns it in the mole's own code is not found.
uintptr_t g_throwBy = 0;
float g_throwAt[3] = {};
DWORD g_throwLands = 0;
void MoleLand() {
    if (!g_throwLands || GetTickCount() < g_throwLands) return;
    g_throwLands = 0;
    const uintptr_t harry = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    float hp[3];
    if (!Readable(harry, 0x10) || !GetPos(harry, hp) || !Readable(g_throwBy, 4)) return;
    const float dx = hp[0] - g_throwAt[0], dy = hp[1] - g_throwAt[1], dz = hp[2] - g_throwAt[2];
    if (dx * dx + dy * dy + dz * dz > 3.0f * 3.0f) {
        LOG("objedit: the mole's throw missed (Harry moved away)");
        return;
    }
    const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(harry);
    if (!Readable(vt + 0xC8, 4)) return;
    // pushed away from the mole (the directional HarryDamage, 6:279 0x4EA7A0: the direction from the
    // given point to Harry, normalised; a zero one made Harry's "frozen" reaction)
    float mp[3] = {0, 0, 0}, dir[3] = {0, 0, 1};
    if (GetPos(g_throwBy, mp)) {
        const float ex = hp[0] - mp[0], ey = hp[1] - mp[1], len = std::sqrt(ex * ex + ey * ey);
        if (len > 0.01f) dir[0] = ex / len, dir[1] = ey / len, dir[2] = 0;
    }
    const float* zero = dir;
    using Damage_t = void(__thiscall*)(void*, float, void*, void*, const float*, float, int);
    reinterpret_cast<Damage_t>(*reinterpret_cast<const uintptr_t*>(vt + 0xC8))(reinterpret_cast<void*>(harry), 1.0f, reinterpret_cast<void*>(harry),
                                                                              reinterpret_cast<void*>(g_throwBy), zero, 1.0f, 0);
    const uintptr_t pl = *reinterpret_cast<const volatile uintptr_t*>(0x9170A0);
    LOG("objedit: the mole's throw hit Harry (health now %d, state %d)", Readable(pl + 0x638, 4) ? *reinterpret_cast<const int32_t*>(pl + 0x638) : -1,
        Readable(harry + 0x3DC, 2) ? *reinterpret_cast<const int16_t*>(harry + 0x3DC) : -1);
}
void MoleTick() {
    static DWORD next = 0;
    MoleLand();
    if (g_moles.empty() || GetTickCount() < next) return;
    next = GetTickCount() + 3200;
    const uintptr_t harry = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    float hp[3];
    if (!Readable(harry, 0x10) || !GetPos(harry, hp)) return;
    for (uintptr_t m : g_moles) {
        if (!Readable(m, 0x648) || *reinterpret_cast<const uintptr_t*>(m) != 0x88A668) continue;
        float mp[3];
        if (!GetPos(m, mp)) continue;
        const float d = std::sqrt((mp[0] - hp[0]) * (mp[0] - hp[0]) + (mp[1] - hp[1]) * (mp[1] - hp[1]) + (mp[2] - hp[2]) * (mp[2] - hp[2]));
        if (d > 35.0f) continue;
        if (*reinterpret_cast<const uintptr_t*>(m + 0x37C) != harry) {
            reinterpret_cast<void(__thiscall*)(void*, void*)>(0x4189B0)(reinterpret_cast<void*>(m), reinterpret_cast<void*>(harry));
            *reinterpret_cast<float*>(m + 0x644) = 0.6f;
            LOG("objedit: mole %08X: Harry is his target (%.1f units away)", static_cast<unsigned>(m), d);
        }
        reinterpret_cast<void(__thiscall*)(void*)>(0x4185F0)(reinterpret_cast<void*>(m));  // TurnBeastToFaceTarget
        PlayAnim(m, 0xC562E551u, false);  // "themoleanimthrow"
        g_throwBy = m, std::memcpy(g_throwAt, hp, sizeof(hp)), g_throwLands = GetTickCount() + 1100;
    }
}

// noclip's "hidden" (dev.cpp): every beast's "Harry is safe from me" (+0x669, what the script native
// SetHarrySafeFromMe 7:95 sets on a beast: 0x424220) set while Harry flies, each beast's own value put
// back after. A beast is any object the engine's type check (0x6F3930, thiscall(object, type)) finds
// to be one (EIBeast's type 0x90D36C).
std::map<uintptr_t, uint8_t> g_safeWas;
void HideHarryFromBeasts(bool on) {
    if (!on) {
        for (const auto& kv : g_safeWas)
            if (Readable(kv.first + 0x669, 1)) *reinterpret_cast<uint8_t*>(kv.first + 0x669) = kv.second;
        g_safeWas.clear();
        return;
    }
    std::vector<Obj> all;
    Enumerate(all);
    using Cast_t = void*(__thiscall*)(void*, const void*);
    for (const Obj& o : all) {
        if (!Readable(o.inst, 4)) continue;
        const uintptr_t b = reinterpret_cast<uintptr_t>(reinterpret_cast<Cast_t>(0x6F3930)(reinterpret_cast<void*>(o.inst), reinterpret_cast<const void*>(0x90D36C)));
        if (!b || !Readable(b + 0x669, 1)) continue;
        if (!g_safeWas.count(b)) g_safeWas[b] = *reinterpret_cast<uint8_t*>(b + 0x669);
        *reinterpret_cast<uint8_t*>(b + 0x669) = 1;
    }
    static size_t told = static_cast<size_t>(-1);
    if (g_safeWas.size() != told) told = g_safeWas.size(), LOG("objedit: %u enem%s don't see Harry", static_cast<unsigned>(told), told == 1 ? "y" : "ies");
}

void ReviveCut() {
    std::vector<Obj> all;
    Enumerate(all);
    g_moles.clear();
    for (const Obj& o : all) {
        if (o.vt != 0x88A668) continue;
        g_moles.push_back(o.inst);
        const uintptr_t ctl = o.inst + 0xB4;
        std::vector<std::pair<uint32_t, uintptr_t>> ch;
        if (Readable(ctl + 0x2C + 8, 4)) Channels(*reinterpret_cast<const uintptr_t*>(ctl + 0x2C + 8), ch, 0);
        int empty = 0;
        for (auto& c : ch)
            if (!Readable(c.second + 0x78, 4) || !*reinterpret_cast<const uintptr_t*>(c.second + 0x78)) ++empty;
        LOG("objedit: mole %08X: %u animation channels, %d without an animation", static_cast<unsigned>(o.inst), static_cast<unsigned>(ch.size()), empty);
        PlayAnim(o.inst, 0xC562E551u, false);  // "themoleanimthrow"
    }
}

void LoadAnimList(uint32_t level) {
    g_animList = AnimList();
    g_animList.level = level;
    Bytes b;
    leveldata::Dataset ds;
    if (!resmod::ReadCurrent("Datasets", level, b) || !ds.Parse(b.data(), b.size())) return;
    if (const leveldata::DsSection* a = ds.Section("Animations"))
        for (const auto& e : a->entries) {
            std::string n;
            for (size_t i = 0; i < e.data.size() && i < 80 && e.data[i]; ++i) n.push_back(static_cast<char>(e.data[i]));
            g_animList.anims.push_back({n, e.hash});
        }
    std::sort(g_animList.anims.begin(), g_animList.anims.end());
}

void QueueCall(std::function<void()> f) {
    EnterCriticalSection(&g_cs);
    g_calls.push_back(std::move(f));
    LeaveCriticalSection(&g_cs);
}

void AnimPanel(const Obj& s) {
    if (g_animList.level != g_levelHash) {
        if (ImGui::Button("Load this map's animations")) LoadAnimList(g_levelHash);
        return;
    }
    // filter defaults to the character's prefix: animations are named "<model>anim<name>", and the
    // character's channels already hold some of its own (read here, without calling the game)
    static uintptr_t filterFor = 0;
    if (filterFor != s.inst) {
        filterFor = s.inst;
        g_animPick = -1;
        std::string pre;
        const uintptr_t ctl = s.inst + 0xB4;
        if (Readable(ctl + 0x2C, 0x10)) {
            std::vector<std::pair<uint32_t, uintptr_t>> ch;
            Channels(*reinterpret_cast<const uintptr_t*>(ctl + 0x2C + 8), ch, 0);
            for (auto& c : ch) {
                const uintptr_t res = Readable(c.second + 0x78, 4) ? *reinterpret_cast<const uintptr_t*>(c.second + 0x78) : 0;
                if (!Readable(res + 0xC, 4)) continue;
                const uint32_t h = *reinterpret_cast<const uint32_t*>(res + 0xC);
                for (const auto& an : g_animList.anims)
                    if (an.second == h) {
                        const size_t k = an.first.find("anim");
                        if (k != std::string::npos && k > 0) pre = an.first.substr(0, k);
                        break;
                    }
                if (!pre.empty()) break;
            }
        }
        if (pre.empty()) {
            pre = s.cls.substr(2);
            for (auto& c : pre) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (pre.size() > 5) pre.resize(5);
        }
        lstrcpynA(g_animFilter, pre.c_str(), sizeof(g_animFilter));
    }
    ImGui::SetNextItemWidth(160);
    ImGui::InputTextWithHint("##af", "filter", g_animFilter, sizeof(g_animFilter));
    ImGui::SameLine();
    std::vector<int> shown;
    std::string f = g_animFilter;
    for (auto& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (int i = 0; i < static_cast<int>(g_animList.anims.size()); ++i) {
        std::string n = g_animList.anims[i].first;
        for (auto& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (f.empty() || n.find(f) != std::string::npos) shown.push_back(i);
    }
    ImGui::SetNextItemWidth(280);
    const char* cur = g_animPick >= 0 && g_animPick < static_cast<int>(g_animList.anims.size()) ? g_animList.anims[g_animPick].first.c_str() : "(pick)";
    if (ImGui::BeginCombo("##anim", cur, ImGuiComboFlags_HeightLarge)) {
        for (int i : shown)
            if (ImGui::Selectable(g_animList.anims[i].first.c_str(), i == g_animPick)) g_animPick = i;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%d/%d", static_cast<int>(shown.size()), static_cast<int>(g_animList.anims.size()));
    const uintptr_t inst = s.inst;
    if (ImGui::Button("Play") && g_animPick >= 0) {
        const uint32_t h = g_animList.anims[g_animPick].second;
        QueueCall([inst, h] { PlayAnim(inst, h, false); });
    }
    ImGui::SameLine();
    if (ImGui::Button("Restore")) QueueCall([inst] { PlayAnim(inst, 0, true); });
    ImGui::SameLine();
    ImGui::TextDisabled("(another skeleton's animation plays wrong or not at all)");
}

// ---------------------------------------------------------------- animation test (test map)
// Every cast member plays its own animations one after another (a new one every few seconds), so
// the jiggle springs, chest and cloth can be judged on real motion rather than idles.
bool g_animTest = false, g_animTestWas = false;
std::map<uintptr_t, int> g_animTestNext;  // inst -> index into its list
DWORD g_animTestAt = 0;
std::string AnimPrefix(uintptr_t inst) {
    const uintptr_t ctl = inst + 0xB4;
    if (!Readable(ctl + 0x2C, 0x10)) return "";
    std::vector<std::pair<uint32_t, uintptr_t>> ch;
    Channels(*reinterpret_cast<const uintptr_t*>(ctl + 0x2C + 8), ch, 0);
    for (auto& c : ch) {
        const uintptr_t res = Readable(c.second + 0x78, 4) ? *reinterpret_cast<const uintptr_t*>(c.second + 0x78) : 0;
        if (!Readable(res + 0xC, 4)) continue;
        // a channel may already play another character's animation (the test's own): use the
        // saved originals when there are some
        uint32_t h = *reinterpret_cast<const uint32_t*>(res + 0xC);
        auto sv = g_animSaved.find(inst);
        if (sv != g_animSaved.end() && !sv->second.empty()) h = sv->second.front().second;
        for (const auto& an : g_animList.anims)
            if (an.second == h) {
                const size_t k = an.first.find("anim");
                if (k != std::string::npos && k > 0) return an.first.substr(0, k + 4);
            }
    }
    return "";
}
// game thread
void AnimTestTick(const std::vector<Obj>& objs) {
    if (!g_animTest) {
        if (g_animTestWas) {  // put everyone back
            std::vector<uintptr_t> keys;
            for (auto& kv : g_animSaved) keys.push_back(kv.first);
            for (uintptr_t k : keys)
                for (const Obj& o : objs)
                    if (o.inst == k) PlayAnim(k, 0, true);
            g_animTestNext.clear();
            g_animTestWas = false;
        }
        return;
    }
    if (GetTickCount() - g_animTestAt < 3500) return;
    g_animTestAt = GetTickCount();
    if (g_animList.level != g_levelHash) LoadAnimList(g_levelHash);
    g_animTestWas = true;
    int played = 0;
    for (const Obj& o : objs) {
        if (!testscene::IsCastName(o.name.c_str()) || (o.kind != kCharacter && o.kind != kBeast)) continue;
        const std::string pre = AnimPrefix(o.inst);
        if (pre.empty()) continue;
        std::vector<uint32_t> mine;
        for (const auto& an : g_animList.anims)
            if (an.first.compare(0, pre.size(), pre) == 0) mine.push_back(an.second);
        if (mine.empty()) continue;
        int& i = g_animTestNext[o.inst];
        PlayAnim(o.inst, mine[static_cast<size_t>(i) % mine.size()], false);
        ++i;
        ++played;
    }
    static int logged = -1;
    if (played != logged) LOG("objedit: animation test: %d characters cycling their animations", played), logged = played;
}

// ---------------------------------------------------------------- jiggle view
void DrawJiggle() {
    std::vector<jiggle::DebugSpring> sp;
    int rigs = 0;
    jiggle::DebugSprings(sp, &rigs);
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float sc = ImGui::GetFontSize() / 13.0f;
    for (const auto& d : sp) {
        float x0, y0, x1, y1, dd;
        if (!postfx::WorldToScreen(d.bone, &x0, &y0, &dd) || dd > g_labelRange) continue;
        if (!postfx::WorldToScreen(d.point, &x1, &y1, &dd)) continue;
        dl->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(255, 80, 200, 255), 2 * sc);
        dl->AddCircleFilled(ImVec2(x1, y1), 2.5f * sc, IM_COL32(255, 80, 200, 255), 8);
    }
}

// ---------------------------------------------------------------- map files
mapedit::Pending g_pend;
uint32_t g_pendLevel = 0;
std::string g_mapMsg;
std::vector<mapedit::Added> g_palette;
int g_palPick = 0;

void AheadOfHarry(const float* hp, float ahead, float* out) {
    float cam[3], f[2] = {1, 0};
    if (postfx::CameraPos(cam)) {
        const float dx = hp[0] - cam[0], dy = hp[1] - cam[1], l = std::sqrt(dx * dx + dy * dy);
        if (l > 0.01f) f[0] = dx / l, f[1] = dy / l;
    }
    out[0] = hp[0] + f[0] * ahead;
    out[1] = hp[1] + f[1] * ahead;
    out[2] = hp[2] + 0.5f;
}

std::vector<uint32_t> KnownHashes(const std::vector<Obj>& objs) {
    std::vector<uint32_t> k;
    for (const Obj& o : objs) k.push_back(o.key);
    return k;
}

void SaveAndReload(const std::string& map, const std::vector<Obj>& objs) {
    std::map<uint32_t, mapedit::Vec3> moved;
    EnterCriticalSection(&g_cs);
    moved = g_movedTo;
    LeaveCriticalSection(&g_cs);
    mapedit::Pending p = g_pend;
    for (auto& kv : moved)
        if (kv.first != 0x780BF795) p.moves[kv.first] = kv.second;  // not Harry
    for (const Obj& o : objs) p.loadPos[o.key] = mapedit::Vec3{{o.loadPos[0], o.loadPos[1], o.loadPos[2]}};
    if (mapedit::Save(map, g_levelHash, p, KnownHashes(objs), g_mapMsg)) {
        g_pend = mapedit::Pending();
        levels::Request(map.c_str());
    }
}

void MapFilePanel(const std::string& map, const std::vector<Obj>& objs) {
    std::map<uint32_t, mapedit::Vec3> moved;
    EnterCriticalSection(&g_cs);
    moved = g_movedTo;
    LeaveCriticalSection(&g_cs);
    ImGui::Text("%s: %s", map.c_str(), mapedit::HasSaved(map) ? "has saved edits (Game\\mods\\res\\Levels)" : "original");
    ImGui::Text("Not saved yet: %d moved, %d added, %d removed", static_cast<int>(moved.size()), static_cast<int>(g_pend.adds.size()),
                static_cast<int>(g_pend.deletes.size()));
    ImGui::TextDisabled("Static objects (plants, ladders...) and Harry aren't saved; characters start where they're placed.");
    if (ImGui::Button("Save map and reload")) SaveAndReload(map, objs);
    ImGui::SameLine();
    if (ImGui::Button("Discard unsaved")) {
        g_pend = mapedit::Pending();
        EnterCriticalSection(&g_cs);
        g_movedTo.clear();
        LeaveCriticalSection(&g_cs);
        levels::Request(map.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button("Revert to original")) {
        if (mapedit::Revert(map, g_levelHash, g_mapMsg)) levels::Request(map.c_str());
    }
    if (!g_mapMsg.empty()) ImGui::TextWrapped("%s", g_mapMsg.c_str());

    ImGui::SeparatorText("All maps");
    static std::vector<std::string> edited;
    static int frames = 0;
    if (frames++ % 60 == 0) edited = mapedit::EditedMaps();
    if (edited.empty()) {
        ImGui::TextDisabled("No story map has saved edits.");
    } else {
        std::string list;
        for (const std::string& m : edited) list += (list.empty() ? "" : ", ") + m;
        ImGui::TextWrapped("Maps with saved edits: %s", list.c_str());
        if (ImGui::Button("Revert all maps to the original")) {
            const bool here = std::find(edited.begin(), edited.end(), map) != edited.end();
            mapedit::RevertAll(g_mapMsg);
            edited = mapedit::EditedMaps();
            if (here) levels::Request(map.c_str());
        }
        menu::Help("Removes every object added, moved or deleted in the story maps (Game\\mods\\res\\Levels and\n"
                   "Datasets). New maps (u01..u08) and compiled test maps are kept.");
    }
    if (ImGui::Checkbox("Temporary edits: throw them away when the game closes", &g_cfg.tempMapEdits)) SaveConfig();
    menu::Help("Edits still work while you play; when the game closes (or, after a crash, at the next start) every story\n"
               "map goes back to the original. Off: edits stay until you revert them.");
}

bool g_addReload = true;
void AddPanel(const float* hp, bool hok, const std::string& map, const std::vector<Obj>& objs) {
    if (g_palette.empty() || ImGui::Button("Refresh list")) g_palette = mapedit::Palette(g_levelHash);
    if (g_palette.empty()) {
        ImGui::TextDisabled("Nothing to add yet (the test map's cast is still being built?)");
        return;
    }
    if (g_palPick >= static_cast<int>(g_palette.size())) g_palPick = 0;
    ImGui::SetNextItemWidth(320);
    if (ImGui::BeginCombo("##pal", (g_palette[g_palPick].base + "  (" + g_palette[g_palPick].cls + ")").c_str(), ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < static_cast<int>(g_palette.size()); ++i)
            if (ImGui::Selectable((g_palette[i].base + "  (" + g_palette[i].cls + ")").c_str(), i == g_palPick)) g_palPick = i;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Add in front of Harry") && hok) {
        mapedit::Added a = g_palette[g_palPick];
        AheadOfHarry(hp, 4.0f, a.pos.v);
        g_pend.adds.push_back(a);
        g_mapMsg = a.base + " added: Save map to see it";
        if (g_addReload) SaveAndReload(map, objs);
    }
    ImGui::Checkbox("Save and reload right away", &g_addReload);
    ImGui::SameLine();
    menu::Help("Objects only appear once the map is saved and loaded again (the game builds them when a map loads).\n"
               "Untick to place several and save them together (Map file tab).");
    ImGui::TextDisabled("Characters from the test map's cast work in the test map and in new maps (their data is there).");
}

void NewMapsPanel() {
    ImGui::TextWrapped("New maps start as the test map's empty field (its ground, sky and light) with no objects. Add objects "
                       "(Add tab), move them, save. Up to %d maps: u01..u%02d.", mapedit::SlotCount(), mapedit::SlotCount());
    for (int i = 0; i < mapedit::SlotCount(); ++i) {
        ImGui::PushID(i);
        const std::string n = mapedit::SlotName(i);
        const bool ex = mapedit::SlotExists(i);
        ImGui::Text("%s  %s", n.c_str(), ex ? "" : "(empty)");
        ImGui::SameLine(120);
        if (!ex) {
            if (ImGui::Button("Create")) {
                if (mapedit::CreateMap(i, g_mapMsg)) levels::Request(n.c_str());
            }
        } else {
            if (ImGui::Button("Load")) levels::Request(n.c_str());
            ImGui::SameLine();
            if (ImGui::Button("Delete")) mapedit::DeleteMap(i, g_mapMsg);
        }
        ImGui::PopID();
    }
    if (!g_mapMsg.empty()) ImGui::TextWrapped("%s", g_mapMsg.c_str());
}

void TestMapPanel() {
    ImGui::TextWrapped("Test map cast: %s", testscene::Status());
    if (ImGui::Button("Load the test map")) levels::Request("gym");
    ImGui::SameLine();
    if (ImGui::Button("New spots for the cast")) {
        if (testscene::Reshuffle()) levels::Request("gym");
    }
    if (ImGui::Button("Bhop runway")) {  // runway.cpp: a long flat strip south of the gym
        float p[3];
        runway::Start(p);
        dev::GoTo("gym", p);
        menu::RequestClose();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A 3000-unit flat strip next to the test map for practising chained hops.");
    ImGui::Checkbox("Show jiggle springs (bone -> simulated point)", &g_cfg.jiggleView);
    ImGui::SameLine();
    if (ImGui::Button("Shake everyone's jiggle bones")) jiggle::Kick(4.0f);
    ImGui::Checkbox("Animation test (the cast cycles through its own animations)", &g_animTest);
    ImGui::TextDisabled("[TestMap] Cast=0 in ptlefix.ini turns the cast off.");
}

void SelectedPanel(const Obj* s, const std::vector<Obj>& objs, const float* hp, bool hok) {
    if (!s) {
        ImGui::TextDisabled("Pick an object in the list, or click its label in the world.");
        return;
    }
    ImGui::Text("%s  (%s, %s)  hash %08X  @%08X", s->name.c_str(), s->cls.c_str(), kKindName[s->kind], static_cast<unsigned>(s->key),
                static_cast<unsigned>(s->inst));
    if (const char* what = ClassInfo(s->cls)) ImGui::TextDisabled("%s", what);
    {  // 0.63.1: more about it
        std::string is;
        if (s->kind == kCharacter) is += "character (SetPosition), ";
        if (s->kind == kPlatform) is += "platform (MoveTo), ";
        if (s->kind == kBeast) is += "beast (enemy / creature AI), ";
        if (s->cine) is += "cutscene, ";
        if (s->hasBox) is += "static with a bounding box, ";
        if (!is.empty()) is.resize(is.size() - 2);
        ImGui::TextDisabled("vtable %06X   GetPosition %06X   %s", static_cast<unsigned>(s->vt), static_cast<unsigned>(Virt(s->inst, 0x88)), is.c_str());
        if (s->hasBox)
            ImGui::TextDisabled("Box (%.2f, %.2f, %.2f) to (%.2f, %.2f, %.2f), size %.2f x %.2f x %.2f", s->bmin[0], s->bmin[1], s->bmin[2], s->bmax[0],
                                s->bmax[1], s->bmax[2], s->bmax[0] - s->bmin[0], s->bmax[1] - s->bmin[1], s->bmax[2] - s->bmin[2]);
        if (s->cine) ImGui::TextDisabled("Played %d time(s) this visit.", s->played);
        if (s->cls == "EIHarry" && Readable(s->inst + 0x870, 0x10) && Readable(s->inst + 0x634, 8) && Readable(s->inst + 0x3DC, 2))
            ImGui::TextDisabled("Health %d / %d   state %d", *reinterpret_cast<const int*>(s->inst + 0x638), *reinterpret_cast<const int*>(s->inst + 0x634),
                                *reinterpret_cast<const int16_t*>(s->inst + 0x3DC));
    }
    if (!s->hasPos) {
        ImGui::TextDisabled("No position.");
        if (g_memView) MemView(s->inst);
        return;
    }
    const bool isHarry = s->cls == "EIHarry";
    ImGui::Text("Position (%.2f, %.2f, %.2f)", s->pos[0], s->pos[1], s->pos[2]);
    {
        const float dx = s->pos[0] - s->loadPos[0], dy = s->pos[1] - s->loadPos[1], dz = s->pos[2] - s->loadPos[2];
        const float mv = std::sqrt(dx * dx + dy * dy + dz * dz);
        ImGui::SameLine();
        if (s->dist < 1e8f && !isHarry) ImGui::TextDisabled("  %.1f from Harry", s->dist);
        if (mv > 0.05f) {
            ImGui::SameLine();
            ImGui::TextDisabled("  moved %.1f since the map loaded (from %.1f, %.1f, %.1f)", mv, s->loadPos[0], s->loadPos[1], s->loadPos[2]);
        }
        char cmd[96];
        std::snprintf(cmd, sizeof(cmd), "pos %.2f %.2f %.2f", s->pos[0], s->pos[1], s->pos[2] + 0.3f);
        if (ImGui::SmallButton("Copy as a pos command")) ImGui::SetClipboardText(cmd);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n(for ptlefix_cmd.txt: puts Harry there)", cmd);
        ImGui::SameLine();
        if (ImGui::SmallButton("Copy name and hash")) {
            char b[160];
            std::snprintf(b, sizeof(b), "%s %08X %s", s->name.c_str(), static_cast<unsigned>(s->key), s->cls.c_str());
            ImGui::SetClipboardText(b);
        }
    }
    if (!isHarry && ImGui::Button("Teleport Harry here")) {
        const float p[3] = {s->pos[0], s->pos[1], s->pos[2] + 0.3f};
        Queue(Action::Teleport, 0, p);
    }
    if (!isHarry && s->kind != kCamera) {
        ImGui::SameLine();
        if (ImGui::Button("Duplicate") && hok) {
            mapedit::Added a;
            if (mapedit::RecordOf(g_levelHash, s->key, KnownHashes(objs), a)) {
                AheadOfHarry(hp, 4.0f, a.pos.v);
                g_pend.adds.push_back(a);
                g_mapMsg = s->name + " copied: Save map (Map file) to see it";
            } else {
                g_mapMsg = "this object's record can't be told apart in the map file";
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove from map")) {
            g_pend.deletes.push_back(s->key);
            g_mapMsg = s->name + " will be removed when the map is saved";
        }
    }
    const bool movable = s->kind == kCharacter || s->kind == kPlatform || s->kind == kBeast;
    if (movable) {
        if (!isHarry) ImGui::SameLine();
        if (!isHarry && ImGui::Button("Bring to Harry") && hok) {
            float p[3];
            AheadOfHarry(hp, s->kind == kPlatform ? 6.0f : 2.5f, p);
            p[2] = hp[2] + (s->kind == kPlatform ? 0.0f : 0.3f);
            Queue(Action::Move, s->inst, p);
        }
        if (g_editFor != s->inst) {
            std::memcpy(g_edit, s->pos, sizeof(g_edit));
            g_editFor = s->inst;
        }
        ImGui::SetNextItemWidth(300);
        ImGui::DragFloat3("##pos", g_edit, 0.1f, 0, 0, "%.2f");
        ImGui::SameLine();
        if (ImGui::Button("Move")) Queue(Action::Move, s->inst, g_edit);
        ImGui::SameLine();
        if (ImGui::Button("Reset##edit")) std::memcpy(g_edit, s->pos, sizeof(g_edit));
        ImGui::SetNextItemWidth(120);
        ImGui::SliderFloat("Nudge step", &g_step, 0.1f, 10.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
        static const char* const ax[] = {"X", "Y", "Z"};
        for (int i = 0; i < 3; ++i) {
            ImGui::SameLine();
            ImGui::PushID(i);
            float d[3] = {0, 0, 0};
            char l[8];
            std::snprintf(l, sizeof(l), "-%s", ax[i]);
            if (ImGui::Button(l)) d[i] = -g_step, Queue(Action::Nudge, s->inst, d);
            ImGui::SameLine();
            std::snprintf(l, sizeof(l), "+%s", ax[i]);
            if (ImGui::Button(l)) d[i] = g_step, Queue(Action::Nudge, s->inst, d);
            ImGui::PopID();
        }
        if (s->kind == kPlatform) {
            ImGui::SetNextItemWidth(120);
            ImGui::SliderFloat("Glide time (s)", &g_moveDur, 0.0f, 5.0f, "%.1f");
        }
    } else if (s->kind != kCamera) {
        ImGui::TextDisabled("Static object: it can be removed or copied, not moved live.");
    }
    if (s->kind == kCharacter || s->kind == kBeast) {
        ImGui::SeparatorText("Animation");
        AnimPanel(*s);
    }
    if (!g_mapMsg.empty()) ImGui::TextWrapped("%s", g_mapMsg.c_str());
    ImGui::SeparatorText("Debug");
    if (s->hasBox) {
        ImGui::Checkbox("Outline its box", &g_selBox);
        ImGui::SameLine();
    }
    ImGui::Checkbox("Memory view", &g_memView);
    if (g_memView) MemView(s->inst);
}

void Tab() {
    if (!g_cfg.devFeatures) {
        ImGui::TextWrapped("The object editor is locked. Turn on \"Debug and cheat features\" in the launcher (System) to use it.");
        if (ImGui::CollapsingHeader("Test map", ImGuiTreeNodeFlags_DefaultOpen)) TestMapPanel();
        return;
    }
    g_wantTick = GetTickCount();
    std::vector<Obj> objs;
    std::string map;
    float hp[3];
    bool hok;
    EnterCriticalSection(&g_cs);
    objs = g_objs;
    map = g_map;
    std::memcpy(hp, g_harryPos, sizeof(hp));
    hok = g_harryOk;
    LeaveCriticalSection(&g_cs);

    if (map.empty()) {
        ImGui::TextWrapped("Load a map first (Gameplay > Maps, or the book's PLAY TEST MAP). The editor lists the objects of the map "
                           "being played.");
        if (ImGui::CollapsingHeader("New maps")) NewMapsPanel();
        return;
    }
    if (g_pendLevel != g_levelHash) {  // another map: unsaved additions/removals belong to the old one
        g_pend = mapedit::Pending();
        g_pendLevel = g_levelHash;
        g_mapMsg.clear();
    }
    ImGui::Text("Map: %s   objects: %d", map.c_str(), static_cast<int>(objs.size()));
    if (hok) {
        ImGui::SameLine();
        ImGui::TextDisabled("  Harry (%.1f, %.1f, %.1f)", hp[0], hp[1], hp[2]);
    }
    ImGui::Checkbox("Name labels over objects", &g_labels);
    ImGui::SameLine();
    ImGui::Checkbox("Keep labels with the menu closed", &g_labelsClosed);
    ImGui::SameLine();
    ImGui::Checkbox("Hide cameras", &g_hideCams);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140);
    ImGui::SliderFloat("##range", &g_labelRange, 5, 500, "range %.0f", ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    if (ImGui::Button("Copy list")) ImGui::SetClipboardText(ListText(objs, map).c_str());
    ImGui::SetNextItemWidth(170);
    static const char* const kInfo[] = {"Labels: name", "Labels: + class", "Labels: + distance", "Labels: everything"};
    ImGui::Combo("##labelinfo", &g_labelInfo, kInfo, 4);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("What the labels over the objects say. Everything adds the kind, the name hash, the position, how far it has\n"
                          "moved since the map loaded and, for cutscenes, how many times they have played.");
    ImGui::SameLine();
    ImGui::Checkbox("Outline boxes", &g_boxes);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Draws the bounding box of the static objects within the label range: trigger volumes (EIAreaBox,\n"
                          "orange), ladders, danger zones... The selected one is always outlined in yellow.");
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##filter", "filter: name, class or kind", g_filter, sizeof(g_filter));
    ImGui::SameLine();
    ImGui::TextDisabled("Show:");
    static const char* const kKindShow[] = {"static", "characters", "platforms", "", "beasts"};
    for (int k : {1, 4, 2, 0}) {
        ImGui::SameLine();
        ImGui::Checkbox(kKindShow[k], &g_showKind[k]);
    }
    if (ImGui::CollapsingHeader("Classes in this map")) {
        std::map<std::string, int> per;
        for (const Obj& o : objs) ++per[o.cls];
        if (ImGui::BeginTable("cls", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV, ImVec2(0, 160))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Class", ImGuiTableColumnFlags_WidthFixed, 170);
            ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 34);
            ImGui::TableSetupColumn("What it is");
            ImGui::TableHeadersRow();
            for (const auto& e : per) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (ImGui::Selectable(e.first.c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) lstrcpynA(g_filter, e.first.c_str(), sizeof(g_filter));
                ImGui::TableNextColumn();
                ImGui::Text("%d", e.second);
                ImGui::TableNextColumn();
                const char* w = ClassInfo(e.first);
                ImGui::TextDisabled("%s", w ? w : "");
            }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Click a class to filter the list by it.");
    }
    if (g_labels) DrawLabels(objs, true);
    DrawBoxes(objs);
    if (g_cfg.jiggleView) DrawJiggle();

    std::sort(objs.begin(), objs.end(), [](const Obj& a, const Obj& b) { return a.dist < b.dist; });
    auto match = [](const Obj& o) {
        if ((g_hideCams && o.kind == kCamera) || !g_showKind[o.kind]) return false;
        if (!g_filter[0]) return true;
        std::string f = g_filter, n = o.name + " " + o.cls + " " + kKindName[o.kind];
        for (auto& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (auto& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return n.find(f) != std::string::npos;
    };
    const float listH = std::max(100.0f, ImGui::GetContentRegionAvail().y * 0.38f);
    if (ImGui::BeginTable("objs", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable,
                          ImVec2(0, listH))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("Class");
        ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("Distance", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableHeadersRow();
        for (const Obj& o : objs) {
            if (!match(o)) continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(reinterpret_cast<void*>(o.inst));
            if (ImGui::Selectable(o.name.c_str(), o.inst == g_sel, ImGuiSelectableFlags_SpanAllColumns)) g_sel = o.inst;
            ImGui::PopID();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(o.cls.c_str());
            if (ImGui::IsItemHovered())
                if (const char* w = ClassInfo(o.cls)) ImGui::SetTooltip("%s", w);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(kKindName[o.kind]);
            ImGui::TableNextColumn();
            if (o.hasPos && hok) ImGui::Text("%.1f", o.dist); else ImGui::TextDisabled("-");
        }
        ImGui::EndTable();
    }

    const Obj* s = nullptr;
    for (const Obj& o : objs)
        if (o.inst == g_sel) s = &o;
    g_pickTab = false;
    if (ImGui::BeginTabBar("objtabs")) {
        if (ImGui::BeginTabItem("Selected")) {
            SelectedPanel(s, objs, hp, hok);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Add")) {
            AddPanel(hp, hok, map, objs);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Map file")) {
            MapFilePanel(map, objs);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("New maps")) {
            NewMapsPanel();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Test map")) {
            TestMapPanel();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Texture picker")) {
            g_pickTab = true;
            texpick::Panel(&g_pickArmed);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    if (g_pickTab) {
        texpick::DrawMarker();
        if ((g_pickArmed || ImGui::GetIO().KeyCtrl) && ImGui::IsMouseClicked(0) && !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) &&
            !ImGui::IsAnyItemActive()) {
            const ImVec2 m = ImGui::GetMousePos();
            texpick::Request(m.x, m.y);
            g_pickArmed = false;
        }
    } else {
        g_pickArmed = false;
    }
}

}  // namespace

// overlay: draw labels while the menu is closed
bool LabelsWanted() { return (g_labels && g_labelsClosed && g_haveMap) || (g_cfg.jiggleView && levels::InLevel()); }
void DrawClosedLabels() {
    g_wantTick = GetTickCount();
    std::vector<Obj> objs;
    EnterCriticalSection(&g_cs);
    objs = g_objs;
    LeaveCriticalSection(&g_cs);
    if (g_labels && g_labelsClosed && g_haveMap) DrawLabels(objs, false);
    if (g_cfg.jiggleView) DrawJiggle();
}

// game thread (input poll)
bool g_sawOut = false;  // out of a level since the last look (a reload of the same map keeps its address)

// dev.cpp "objs <radius>": the level's instances within radius of Harry, logged (class, name, place)
void LogNear(float radius) {
    std::vector<Obj> v;
    Enumerate(v);
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (!h) return;
    const float* hp = reinterpret_cast<const float*>(h + 0x870);
    int n = 0;
    for (const Obj& o : v) {
        if (!o.hasPos) continue;
        const float dx = o.pos[0] - hp[0], dy = o.pos[1] - hp[1], dz = o.pos[2] - hp[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > radius) continue;
        LOG("objs: %08X %s '%s' at %.1f %.1f %.1f (%.1f away) inst %08X", o.key, o.cls.c_str(), o.name.c_str(), o.pos[0], o.pos[1], o.pos[2], d,
            static_cast<unsigned>(o.inst));
        ++n;
    }
    LOG("objs: %d of %u within %.0f", n, static_cast<unsigned>(v.size()), radius);
}

// levelrepair.cpp (crash filter): the level instance whose object contains address `a` (an object
// pointer on the stack, in a register). Walks the level's instance map without allocating.
bool InstanceAt(uintptr_t a, uint32_t* hash, const char** cls) {
    if (a < 0x10000) return false;
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (!Readable(mgr + 0x1C, 4)) return false;
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(mgr + 0x1C);
    if (!Readable(lvl + 0x59C, 0x14)) return false;
    const uintptr_t buckets = *reinterpret_cast<const uintptr_t*>(lvl + 0x59C + 8);
    const uint32_t count = *reinterpret_cast<const uint32_t*>(lvl + 0x59C + 0xC);
    if (count == 0 || count > 65536 || !Readable(buckets, count * 4)) return false;
    for (uint32_t b = 0; b < count; ++b) {
        uintptr_t e = reinterpret_cast<const uintptr_t*>(buckets)[b];
        for (int guard = 0; e && guard < 4096; ++guard) {
            if (!Readable(e, 0x14)) break;
            const uintptr_t inst = *reinterpret_cast<const uintptr_t*>(e + 0x10);
            e = *reinterpret_cast<const uintptr_t*>(e + 8);
            if (a >= inst && a < inst + 0x400 && Readable(inst, 8)) {
                if (hash) *hash = *reinterpret_cast<const uint32_t*>(inst + 4);
                if (cls) *cls = ClassName(*reinterpret_cast<const uint32_t*>(inst));
                return true;
            }
        }
    }
    return false;
}
const char* ClassOfVtable(uint32_t vt) { return ClassName(vt); }

// noclip's hidden (dev.cpp): enemies don't see Harry while he flies
void HideHarry(bool on) { HideHarryFromBeasts(on); }

void Tick() {
    if (!levels::InLevel()) {
        g_sawOut = true;
        EnterCriticalSection(&g_cs);
        g_objs.clear();
        g_map.clear();
        g_actions.clear();
        g_harryOk = false;
        g_haveMap = false;
        LeaveCriticalSection(&g_cs);
        return;
    }
    std::vector<Action> acts;
    std::vector<std::function<void()>> calls;
    EnterCriticalSection(&g_cs);
    acts.swap(g_actions);
    calls.swap(g_calls);
    LeaveCriticalSection(&g_cs);
    for (auto& c : calls) c();
    // a (re)loaded map: remember where everything starts (saving finds unnamed records by it)
    static uintptr_t lastLevel = 0;
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(*reinterpret_cast<const volatile uintptr_t*>(0x91F858) + 0x1C);
    const bool fresh = lvl != lastLevel || g_sawOut;
    if (fresh) {
        lastLevel = lvl;
        g_sawOut = false;
        g_levelHash = Readable(lvl + 0xC, 4) ? *reinterpret_cast<const uint32_t*>(lvl + 0xC) : 0;
        for (const auto& nm : mapedit::Names(g_levelHash)) g_names[nm.first] = nm.second;  // characters carry their names
        EnterCriticalSection(&g_cs);
        g_loadPos.clear();
        g_movedTo.clear();
        LeaveCriticalSection(&g_cs);
    }
    static DWORD reviveAt = 0;
    if (fresh) reviveAt = GetTickCount() + 2500;
    if (fresh) g_moles.clear();
    if (reviveAt && GetTickCount() > reviveAt) reviveAt = 0, ReviveCut();
    MoleTick();
    if (!fresh && GetTickCount() - g_wantTick > 600 && acts.empty() && !g_animTest && !g_animTestWas) return;

    const std::string map = CurrentMap();
    if (map != g_map || fresh) g_sel = 0, g_editFor = 0;
    std::vector<Obj> now;
    Enumerate(now);
    for (const Action& a : acts) Run(a, now);
    if (!acts.empty()) Enumerate(now);
    if (fresh)
        for (const Obj& o : now)
            if (o.hasPos) g_loadPos[o.key] = mapedit::Vec3{{o.pos[0], o.pos[1], o.pos[2]}};
    for (Obj& o : now) {
        auto it = g_loadPos.find(o.key);
        if (it != g_loadPos.end()) std::memcpy(o.loadPos, it->second.v, 12);
        else std::memcpy(o.loadPos, o.pos, 12);
    }

    float hp[3] = {};
    const uintptr_t harry = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    const bool hok = Readable(harry, 0x10) && GetPos(harry, hp);
    for (Obj& o : now)
        o.dist = hok && o.hasPos ? std::sqrt((o.pos[0] - hp[0]) * (o.pos[0] - hp[0]) + (o.pos[1] - hp[1]) * (o.pos[1] - hp[1]) +
                                             (o.pos[2] - hp[2]) * (o.pos[2] - hp[2]))
                                 : 1e9f;
    EnterCriticalSection(&g_cs);
    g_objs.swap(now);
    if (map != g_map) LOG("objedit: %s: %d objects", map.c_str(), static_cast<int>(g_objs.size()));
    g_map = map;
    g_haveMap = !map.empty();
    std::memcpy(g_harryPos, hp, sizeof(hp));
    g_harryOk = hok;
    g_harry = harry;
    LeaveCriticalSection(&g_cs);
    AnimTestTick(g_objs);  // only this thread writes g_objs
}

// diagnostics: beast setup (0x412AD0, thiscall(typeName, ...)) looks the beast's type up in its
// QuickData; log which beast and type, so a missing row (crash at 0x412ECA) can be traced
using BeastSetup_t = void(__thiscall*)(void*, const char*, int, int, int, int);
BeastSetup_t oBeastSetup = nullptr;
void __fastcall BeastSetup_H(void* self, void*, const char* type, int a, int b, int c, int d) {
    static int n = 0;
    if (n < 200) {
        ++n;
        const uint32_t vt = *reinterpret_cast<uint32_t*>(self);
        const char* cls = ClassName(vt);
        LOG("objedit: beast setup %08X %s type \"%s\"", static_cast<unsigned>(*reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(self) + 4)),
            cls ? cls : "?", type && !IsBadReadPtr(type, 1) ? type : "(null)");
    }
    oBeastSetup(self, type, a, b, c, d);
}

void Install() {
    InitializeCriticalSection(&g_cs);
    if (g_cfg.debugDumpKey)
        oBeastSetup = reinterpret_cast<BeastSetup_t>(patch::Detour(0x412AD0, "55 8B EC 81 EC CC 00 00 00", reinterpret_cast<void*>(&BeastSetup_H)));
    menu::AddTab("Objects", Tab);
}

// ---- the cutscene watcher (F1 > System): the map's in-engine cutscenes
std::vector<Cinematic> Cinematics() {
    g_wantTick = GetTickCount();
    std::vector<Cinematic> out;
    EnterCriticalSection(&g_cs);
    for (const Obj& o : g_objs)
        if (o.cine) out.push_back({o.inst, o.name.empty() ? o.cls : o.name, o.played});
    LeaveCriticalSection(&g_cs);
    std::sort(out.begin(), out.end(), [](const Cinematic& a, const Cinematic& b) { return a.name < b.name; });
    return out;
}
// starts one as the script native StartCinematic does (EICinematic::Start 0x430A10, thiscall(0)),
// on the game thread
void PlayCinematic(uintptr_t inst) {
    EnterCriticalSection(&g_cs);
    g_calls.push_back([inst] {
        bool alive = false;
        for (const Obj& o : g_objs) alive |= o.inst == inst;
        if (!alive || !IsA(inst, kTypeCinematic)) return;
        LOG("objedit: cutscene watcher starts %08X", static_cast<unsigned>(inst));
        reinterpret_cast<void(__thiscall*)(void*, int)>(0x430A10)(reinterpret_cast<void*>(inst), 0);
    });
    LeaveCriticalSection(&g_cs);
}

}  // namespace objedit
