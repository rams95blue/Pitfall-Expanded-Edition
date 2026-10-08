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
// Static instances have no setter (their collision is baked into the level), so they can be
// inspected and visited but not moved yet.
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
#include <string>
#include <unordered_map>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../core/log.h"
#include "../game/vtables_gen.h"
#include "../ui/menu.h"
#include "postfx.h"

namespace levels { bool InLevel(); }

namespace objedit {
namespace {

enum Kind { kStatic = 0, kCharacter = 1, kPlatform = 2, kCamera = 3 };
const char* const kKindName[] = {"static", "character", "platform", "camera"};

struct Obj {
    uint32_t key = 0;
    uintptr_t inst = 0;
    uint32_t vt = 0;
    std::string cls, name;
    float pos[3] = {};
    bool hasPos = false;
    int kind = kStatic;
    float dist = 0;  // to Harry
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
float g_labelRange = 60.0f;
uintptr_t g_sel = 0;
float g_moveDur = 0.0f;
float g_step = 1.0f;
float g_edit[3] = {};
uintptr_t g_editFor = 0;
char g_filter[48] = "";
std::unordered_map<uint32_t, std::string> g_names;  // key -> guessed name (game thread)

const uint32_t kTypeCharacter = 0x910D30, kTypePlatform = 0x90F5D0;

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
        default: break;
    }
    return vtables::ClassOf(vt);
}

// Instance names are only stored as hashes. Exported names follow "<Class><nn>" (GamePlatform03,
// Ladder01, WallTucoTuco01), so try that first, then a few names seen in scripts.
std::string GuessName(uint32_t key, const char* cls) {
    auto it = g_names.find(key);
    if (it != g_names.end()) return it->second;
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
            if (c && std::strncmp(c, "EICamera", 8) == 0) o.kind = kCamera;
            else if (IsA(o.inst, kTypeCharacter)) o.kind = kCharacter;
            else if (IsA(o.inst, kTypePlatform)) o.kind = kPlatform;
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
            else break;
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
        if (!o.hasPos || (g_hideCams && o.kind == kCamera)) continue;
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
                        : o.kind == kCharacter ? IM_COL32(255, 120, 110, 230)
                        : o.kind == kPlatform  ? IM_COL32(110, 200, 255, 230)
                        : o.kind == kCamera    ? IM_COL32(170, 170, 170, 200)
                                               : IM_COL32(150, 255, 150, 220);
        dl->AddCircleFilled(ImVec2(k.x, k.y), (sel ? 5.0f : 3.5f) * sc, col, 10);
        if (sel) dl->AddCircle(ImVec2(k.x, k.y), 11 * sc, col, 20, 2 * sc);
        const char* t = o.name.c_str();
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
    if (interactive && best && ImGui::IsMouseClicked(0) && !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) &&
        !ImGui::IsAnyItemActive())
        g_sel = best;
}

void Tab() {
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
        return;
    }
    ImGui::Text("Map: %s   objects: %d", map.c_str(), static_cast<int>(objs.size()));
    if (hok) {
        ImGui::SameLine();
        ImGui::TextDisabled("  Harry (%.1f, %.1f, %.1f)", hp[0], hp[1], hp[2]);
    }
    ImGui::Checkbox("Labels in the world", &g_labels);
    ImGui::SameLine();
    ImGui::Checkbox("Keep with the menu closed", &g_labelsClosed);
    ImGui::SameLine();
    ImGui::Checkbox("Hide cameras", &g_hideCams);
    ImGui::SetNextItemWidth(220);
    ImGui::SliderFloat("Label range", &g_labelRange, 5, 500, "%.0f units", ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    if (ImGui::Button("Copy list")) ImGui::SetClipboardText(ListText(objs, map).c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Every object (name, class, kind, hash, position) as text, to paste or send.");
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##filter", "filter: name, class or kind", g_filter, sizeof(g_filter));
    if (g_labels) DrawLabels(objs, true);

    std::sort(objs.begin(), objs.end(), [](const Obj& a, const Obj& b) { return a.dist < b.dist; });
    auto match = [](const Obj& o) {
        if (g_hideCams && o.kind == kCamera) return false;
        if (!g_filter[0]) return true;
        std::string f = g_filter, n = o.name + " " + o.cls + " " + kKindName[o.kind];
        for (auto& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (auto& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return n.find(f) != std::string::npos;
    };

    const float listH = std::max(110.0f, ImGui::GetContentRegionAvail().y - 8.4f * ImGui::GetFrameHeightWithSpacing());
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
    ImGui::SeparatorText("Selected");
    if (!s) {
        ImGui::TextDisabled("Pick an object in the list, or click its label in the world.");
        return;
    }
    ImGui::Text("%s  (%s, %s)  hash %08X  @%08X", s->name.c_str(), s->cls.c_str(), kKindName[s->kind], static_cast<unsigned>(s->key),
                static_cast<unsigned>(s->inst));
    if (!s->hasPos) {
        ImGui::TextDisabled("No position.");
        return;
    }
    const bool isHarry = s->cls == "EIHarry";
    ImGui::Text("Position (%.2f, %.2f, %.2f)", s->pos[0], s->pos[1], s->pos[2]);
    // (a character's setter puts its feet about 1.4 above the point; Z is up)
    if (!isHarry && ImGui::Button("Teleport Harry here")) {
        const float p[3] = {s->pos[0], s->pos[1], s->pos[2] + 0.3f};
        Queue(Action::Teleport, 0, p);
    }
    const bool movable = s->kind == kCharacter || s->kind == kPlatform;
    if (!movable) {
        ImGui::TextDisabled(s->kind == kCamera ? "Cameras are placed by their volumes and scripts."
                                               : "Static object: its collision is part of the map file, so it can't move yet.");
        return;
    }
    if (!isHarry) ImGui::SameLine();
    if (!isHarry && ImGui::Button("Bring to Harry") && hok) {
        // in front of Harry, away from the camera (platforms are big: further out)
        float cam[3], f[2] = {1, 0};
        if (postfx::CameraPos(cam)) {
            const float dx = hp[0] - cam[0], dy = hp[1] - cam[1], l = std::sqrt(dx * dx + dy * dy);
            if (l > 0.01f) f[0] = dx / l, f[1] = dy / l;
        }
        const float ahead = s->kind == kPlatform ? 6.0f : 2.5f;
        const float p[3] = {hp[0] + f[0] * ahead, hp[1] + f[1] * ahead, hp[2] + (s->kind == kPlatform ? 0.0f : 0.3f)};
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
        ImGui::TextDisabled("Platforms glide there and then stay; their scripts may move them again.");
    }
}

}  // namespace

// overlay: draw labels while the menu is closed
bool LabelsWanted() { return g_labels && g_labelsClosed && g_haveMap; }
void DrawClosedLabels() {
    g_wantTick = GetTickCount();
    std::vector<Obj> objs;
    EnterCriticalSection(&g_cs);
    objs = g_objs;
    LeaveCriticalSection(&g_cs);
    DrawLabels(objs, false);
}

// game thread (input poll)
void Tick() {
    if (!levels::InLevel()) {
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
    EnterCriticalSection(&g_cs);
    acts.swap(g_actions);
    LeaveCriticalSection(&g_cs);
    if (GetTickCount() - g_wantTick > 600 && acts.empty()) return;

    const std::string map = CurrentMap();
    if (map != g_map) g_sel = 0, g_editFor = 0;
    std::vector<Obj> now;
    Enumerate(now);
    for (const Action& a : acts) Run(a, now);
    if (!acts.empty()) Enumerate(now);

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
}

void Install() {
    InitializeCriticalSection(&g_cs);
    menu::AddTab("Objects", Tab);
}

}  // namespace objedit
