// Gameplay tuning: the developers' tweak variables, editable live from the F1 menu.
//
// 0x4CB530 (called once at start-up from 0x514A3B) registers 70 global variables with a tweak
// file system under their source names (_maxGroundSpeed, _jumpHeight, _camFollowRad, ...). The
// file it names, "d:\tweak.txt", was the dev kit's drive; the retail game never reads one, so
// the variables keep their compiled-in defaults (identical to the Xbox prototypes'). They are
// plain globals that the movement code reads every frame, so writing them changes the game at
// once. A few values are copied into objects; 0x4CBB70 ("apply tweaks", called right after the
// registration) re-derives those: Harry's gravity from _jumpHeight/_jumpDuration, the torch
// light radius, the super-run rate, and the follow camera's default pitch/tilt.
//
// Camera distance/pitch defaults (_camFollowRad, _camDefaultPitch, ...) are overwritten by each
// level and by camera volumes (0x509FA0, 0x469010, script 0x53AAD0), so the menu offers a
// distance multiplier instead (applied in mousecam.cpp on the follow camera's desired distance).
//
// _clipRatio is passed to ECamera 0x634C80, an empty function on PC: it does nothing.
//
// [Tuning] in ptlefix.ini: <variable name>=<value> for every changed variable;
// [Camera] Distance=<multiplier>.
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../core/config.h"
#include "../core/testmode.h"
#include "levelrepair.h"
#include "ssao.h"
#include "../core/log.h"
#include "../ui/menu.h"
#include "resmod.h"
#include "protolevels.h"

namespace water { void Probe(); }
namespace levels {
void Request(const char* name);
void TestMap();
bool InLevel();
const char* NameOf(uint32_t hash);
uint32_t Hash(const char* name);
extern const char* const kKnown[];
extern const char* const kTitle[];
extern const int kKnownCount;
extern const char* const kUnused[];
extern const char* const kUnusedTitle[];
extern const int kUnusedCount;
extern const char* const kExtended;
}  // namespace levels

namespace tutorials { void ResetSeen(); }

namespace dev {
void RequestSaveHere();
void RequestGiveAll();
const char* SaveHereMessage();
}  // namespace dev

namespace tuning {

float g_camDistance = 1.0f;  // read by mousecam
float g_camDistanceSaved = 1.0f;  // [Camera] Distance: what a game starts with (the zoom keys change it while playing)

namespace {

struct Var {
    uintptr_t addr;
    const char* name;
    int type;  // 1 = bool (byte), 2 = float, 4 = int
};
const Var kVars[] = {
    {0x90fcc4, "_slingCameraPitch", 2},
    {0x8ee064, "_slingCameraRadius", 2},
    {0x90fcc8, "_slingCameraTilt", 2},
    {0x8edf98, "_maxSneakSpeed", 2},
    {0x8edf9c, "_maxGroundSpeed", 2},
    {0x8edfa0, "_maxAirSpeed", 2},
    {0x8edfa4, "_maxSuperJumpSpeed", 2},
    {0x8edfa8, "_jumpHeight", 2},
    {0x8edfac, "_superJumpHeight", 2},
    {0x8edfb0, "_jumpDuration", 2},
    {0x8edfb4, "_superJumpDuration", 2},
    {0x8edfb8, "_jumpSlam", 2},
    {0x8edfbc, "_animJumpHeight", 2},
    {0x90fcb0, "_speedJumpHeightAdd", 2},
    {0x90fcb4, "_speedJumpHorizontalAdd", 2},
    {0x8edfc0, "_turnAirSpeed", 2},
    {0x8edfc4, "_fallingDamageTime", 2},
    {0x8edfc8, "_camDefaultPitch", 2},
    {0x8edfcc, "_camDefaultRollPitch", 2},
    {0x8edfd0, "_camDefaultTilt", 2},
    {0x8edfd4, "_camFollowSpring", 2},
    {0x8edfd8, "_camFollowRad", 2},
    {0x8edfdc, "_camLeadLeftRight", 2},
    {0x8edfe0, "_camLeadFrontBack", 2},
    {0x8edfe4, "_camSpinRate", 2},
    {0x8edfe8, "_camRotateRate", 2},
    {0x8edfec, "_camZoomRate", 2},
    {0x8edff0, "_camSpinButtonRate", 2},
    {0x8edff4, "_torchRadius", 2},
    {0x8edff8, "_clipRatio", 2},
    {0x8edffc, "_upperBodyBlend", 2},
    {0x8ee000, "_waitForFunnyIdle", 2},
    {0x90fcb8, "_rulerSize", 2},
    {0x8ee004, "_targetRadius", 2},
    {0x8ee008, "_targetCloseRadius", 2},
    {0x8ee034, "_waterHeightDeep", 2},
    {0x8ee038, "_waterHeightShallow", 2},
    {0x8ee040, "_startSwimWaterHeight", 2},
    {0x8ee03c, "_stopSwimWaterHeight", 2},
    {0x8ee044, "_raftWaterSpeedThrust", 2},
    {0x8ee048, "_raftWaterSpeedStaticFriction", 2},
    {0x8ee04c, "_raftWaterSpeedDynamicFriction", 2},
    {0x8ee050, "_raftWaterSpinThrust", 2},
    {0x8ee054, "_raftWaterSpinStaticFriction", 2},
    {0x8ee058, "_raftWaterSpinDynamicFriction", 2},
    {0x90fcc0, "_ledgedebug", 1},
    {0x8ee05c, "_superRunDepleteTime", 2},
    {0x8ee060, "_superRunReplenishTime", 2},
    {0x8ee00c, "_animSuperJumpHeight", 2},
    {0x8ee010, "_quickTurnScale", 2},
    {0x8ee014, "_airRectify", 2},
    {0x8ee018, "_superRunMaxSpeed", 2},
    {0x8ee01c, "_maxRollSpeed", 2},
    {0x8ee020, "_maxSuperRollSpeed", 2},
    {0x8ee024, "_collisionRadius", 2},
    {0x8ee028, "_havokCollisionRadius", 2},
    {0x8ee02c, "_harrysMass", 2},
    {0x90fcbc, "_drawProxy", 4},
    {0x8ee030, "_proxyFudgeFactor", 2},
    {0x8ee068, "_hotCoalBurnTime", 2},
    {0x8ee06c, "_standUpCrouchStrikeTime", 2},
    {0x8ee070, "_ballRollCrouchDelay", 2},
    {0x8ee074, "_nativeAccuracyPercent", 2},
    {0x8fd0f9, "_bScriptFailAsserts", 1},
    {0x8ee078, "_camVineHeightOffset", 2},
    {0x8ea1c4, "_autoLookAtPointRadius", 2},
    {0x8eab18, "_maxHeadTurn", 2},
    {0x8ee09c, "_slingPowerUpRumbleMax", 2},
    {0x8ee094, "_slingPowerUpChargedRumbleMotor1", 2},
    {0x8ee098, "_slingPowerUpChargedRumbleMotor2", 2},
};
constexpr int kCount = sizeof(kVars) / sizeof(kVars[0]);
float g_default[kCount];

struct Nice {
    const char* name;
    const char* label;
    float lo, hi;
    const char* help;
};
// the ones worth a slider; the rest are under "All variables"
const Nice kMovement[] = {
    {"_maxGroundSpeed", "Run speed", 8, 50, nullptr},
    {"_maxSneakSpeed", "Sneak speed", 2, 20, nullptr},
    {"_maxAirSpeed", "Air speed", 8, 50, "Horizontal speed while jumping."},
    {"_turnAirSpeed", "Air control", 0, 1, "How quickly Harry can change direction in the air."},
    {"_jumpHeight", "Jump height", 3, 20, nullptr},
    {"_jumpDuration", "Jump duration (s)", 0.3f, 1.5f, "Time to the top of a jump; with the height this sets the gravity."},
    {"_superRunMaxSpeed", "Super run speed", 20, 100, nullptr},
    {"_superRunDepleteTime", "Super run duration factor", 0.25f, 5, "Bigger = the super-run meter drains slower."},
    {"_maxRollSpeed", "Roll speed", 10, 60, nullptr},
    {"_fallingDamageTime", "Falling damage after (s)", 0.5f, 10, "Seconds of falling before a landing hurts."},
    {"_quickTurnScale", "Quick turn scale", 0.2f, 3, nullptr},
    {"_torchRadius", "Torch light radius", 10, 100, nullptr},
    {"_waitForFunnyIdle", "Idle animation after (s)", 2, 120, nullptr},
    {"_maxHeadTurn", "Head turn limit (rad)", 0, 1.6f, "How far Harry turns his head to look at things."},
};

volatile bool g_applyPending = false;

int Find(const char* name) {
    for (int i = 0; i < kCount; ++i)
        if (std::strcmp(kVars[i].name, name) == 0) return i;
    return -1;
}

float Get(int i) {
    const Var& v = kVars[i];
    if (v.type == 2) return *reinterpret_cast<volatile float*>(v.addr);
    if (v.type == 1) return *reinterpret_cast<volatile uint8_t*>(v.addr);
    return static_cast<float>(*reinterpret_cast<volatile int32_t*>(v.addr));
}

void Put(int i, float x) {
    const Var& v = kVars[i];
    if (v.type == 2)
        *reinterpret_cast<volatile float*>(v.addr) = x;
    else if (v.type == 1)
        *reinterpret_cast<volatile uint8_t*>(v.addr) = x != 0.0f ? 1 : 0;
    else
        *reinterpret_cast<volatile int32_t*>(v.addr) = static_cast<int32_t>(x);
}

bool Changed(int i) { return std::fabs(Get(i) - g_default[i]) > 1e-6f * (1.0f + std::fabs(g_default[i])); }

void SaveVar(int i) {
    char buf[32] = "";
    if (Changed(i)) snprintf(buf, sizeof(buf), "%g", Get(i));
    WritePrivateProfileStringA("Tuning", kVars[i].name, buf[0] ? buf : nullptr, ConfigPath());
}

void SaveCamera() {
    g_camDistanceSaved = g_camDistance;
    char buf[32];
    snprintf(buf, sizeof(buf), "%.2f", g_camDistance);
    WritePrivateProfileStringA("Camera", "Distance", buf, ConfigPath());
}

void Row(int i, const char* label, float lo, float hi, const char* help) {
    ImGui::PushID(i);
    const Var& v = kVars[i];
    float x = Get(i);
    bool edited = false;
    if (v.type == 1) {
        bool b = x != 0.0f;
        if (ImGui::Checkbox(label, &b)) {
            Put(i, b ? 1.0f : 0.0f);
            SaveVar(i);
            g_applyPending = true;
        }
    } else {
        ImGui::SetNextItemWidth(260 * menu::Scale());
        if (v.type == 2)
            edited = ImGui::SliderFloat(label, &x, lo, hi, "%.3g");
        else
            edited = ImGui::DragFloat(label, &x, 1.0f, lo, hi, "%.0f");
        if (edited) {
            Put(i, x);
            g_applyPending = true;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) SaveVar(i);
    }
    if (help) menu::Help(help);
    if (Changed(i)) {
        ImGui::SameLine();
        char def[48];
        snprintf(def, sizeof(def), "reset (%.3g)", g_default[i]);
        if (ImGui::SmallButton(def)) {
            Put(i, g_default[i]);
            SaveVar(i);
            g_applyPending = true;
        }
    }
    ImGui::PopID();
}

// what the repair left out of a level (mods\repair), with a button to put it all back
void RepairLine(uint32_t h, bool proto) {
    if (const char* k = levelrepair::KnownIssue(h, proto)) ImGui::TextColored(ImVec4(1, 0.65f, 0.3f, 1), "Known problem: %s", k);
    int classes = 0;
    const int n = levelrepair::Count(h, proto, &classes);
    if (levelrepair::Running()) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Repair run: the game restarts by itself after a crash...");
    else if (levelrepair::Message()[0] && std::strstr(levelrepair::Message(), "stays up")) ImGui::TextDisabled("%s", levelrepair::Message());
    if (!n && !classes) return;
    ImGui::TextDisabled("Repaired: %d object(s)%s left out", n, classes ? (" and " + std::to_string(classes) + " kind(s) of object").c_str() : "");
    if (ImGui::IsItemHovered()) {
        std::string t;
        for (const std::string& l : levelrepair::Lines(h, proto)) t += l;
        ImGui::SetTooltip("%s", t.c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(proto ? "Put them back##p" : "Put them back##u")) levelrepair::Clear(h, proto);
}

// 0.54: the testing and map tools live in the Developer tab (cheats.cpp) with noclip and the other
// developer switches
void DrawTestingAndMaps() {
    ImGui::SeparatorText("Testing");
    if (ImGui::Button("Play the debug box")) ::levels::Request("box");
    menu::Help("The test ground: a small closed room of plain blocks (steps of 8 to 48 inches, ramps of 15, 30 and\n"
               "45 degrees, ledges, pillars, a climbable crystal wall) that loads in seconds and runs fast, with\n"
               "the HUD and the items. Try a feature there first. (tools/mapc/examples/make_box.py writes it.)");
    ImGui::SameLine();
    if (ImGui::Button("Give everything")) ::dev::RequestGiveAll();
    menu::Help("Every item (sling, torch, pickaxes, dynamite, shield, raft, gas mask, canteen, smoke bomb),\n"
               "the canteen full, the six heroic upgrades and full health, at once. In a level.");
    {
        // [Debug] BootMap: start the game straight in a map
        static char boot[32] = "";
        static bool read = false;
        if (!read) read = true, GetPrivateProfileStringA("Debug", "BootMap", "", boot, sizeof(boot), ConfigPath());
        bool on = boot[0] != 0;
        if (ImGui::Checkbox("Start the game in the debug box", &on)) {
            lstrcpynA(boot, on ? "box" : "", sizeof(boot));
            WritePrivateProfileStringA("Debug", "BootMap", boot, ConfigPath());
        }
        menu::Help("At startup the title screen and the book are passed by themselves and a new game starts in\n"
                   "the debug box ([Debug] BootMap=box; any map name works there). Loading a save still works.");
        if (on && std::strcmp(boot, "box") != 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("(%s)", boot);
        }
    }
    // test mode: the graphics additions off, but the ones under test
    bool tm = testmode::Active();
    if (ImGui::Checkbox("Test mode: graphics additions off", &tm)) {
        testmode::Set(tm);
        testmode::Save();
    }
    menu::Help("One switch for testing: ambient occlusion, post effects, anti-aliasing, the torch light, the water\n"
               "shader, the longer draw distances and the body physics go off at once (more frames for the test),\n"
               "except what is ticked below as under test. Your own settings come back when it is switched off,\n"
               "and saving the settings while it is on keeps your values. MSAA and resolution stay as they are.");
    if (tm) {
        ImGui::Indent();
        ImGui::TextDisabled("Keep on (under test):");
        for (int i = 0; i < testmode::kCount; ++i) {
            const auto f = static_cast<testmode::Feature>(i);
            bool k = testmode::Keep(f);
            if (ImGui::Checkbox(testmode::Name(f), &k)) {
                testmode::SetKeep(f, k);
                testmode::Save();
            }
        }
        ImGui::Unindent();
    }
    // debug mode: views for checking the graphics
    {
        int v = ssao::GetDebugView();
        bool dm = v != 0;
        if (ImGui::Checkbox("Debug mode: developer views", &dm)) ssao::SetDebugView(dm ? ssao::kViewGrey : ssao::kViewOff), v = ssao::GetDebugView();
        menu::Help("Views for checking the graphics while testing. Grey world: every texture off (the baked light\n"
                   "and vertex colours stay), so the ambient occlusion and the torch light show plainly. Ambient\n"
                   "occlusion only, or on the grey world. AO distance stripes: the depth the AO reads, one stripe\n"
                   "per unit (a jump in them is a depth problem). Wireframe. Off again with the same box.");
        if (dm) {
            ImGui::Indent();
            ImGui::SetNextItemWidth(320 * menu::Scale());
            if (ImGui::BeginCombo("view", ssao::DebugViewName(v))) {
                for (int i = 1; i < ssao::kViewCount; ++i)
                    if (ImGui::Selectable(ssao::DebugViewName(i), i == v)) ssao::SetDebugView(i);
                ImGui::EndCombo();
            }
            ImGui::Unindent();
        }
    }
    // probes: what the AO pass and the follow camera did, into ptlefix.log
    if (ImGui::Button("Probe the AO (this frame)")) ssao::Probe();
    menu::Help("Records the next frame: every projection, render target, clear and see-through draw that bears on the\n"
               "ambient occlusion, where its pass ran and what it read, and the values down the screen's centre (put the\n"
               "character there). The log gets the details (aoprobe), and three pictures are written next to it:\n"
               "ptlefix_probe_depth.bmp, ptlefix_probe_mask.bmp, ptlefix_probe_ao.bmp. Close the menu first for a clean frame:\n"
               "[Debug] AOProbe=1 in the ini does the same from outside (it is read every 1.5 s).");
    ImGui::SameLine();
    {
        static int cp = -1;
        if (cp < 0) cp = GetPrivateProfileIntA("Debug", "CameraProbe", 0, ConfigPath());
        bool c = cp > 0;
        if (ImGui::Checkbox("Camera probe log", &c)) {
            cp = c ? 1 : 0;
            WritePrivateProfileStringA("Debug", "CameraProbe", c ? "1" : "0", ConfigPath());
        }
        menu::Help("Logs the follow camera 4 times a second (camprobe in ptlefix.log): which camera drew the view (the game's\n"
                   "or the look-up one, and why), where the eye is and how far from Harry's chest, the distances (wanted,\n"
                   "current, base, zoom), pitch and yaw, the wall test. Whenever the camera comes within 3 units of Harry it\n"
                   "logs every frame, marked CLOSE. Turn it on, reproduce the problem, send ptlefix.log.");
    }
    ImGui::SameLine();
    {
        static int sp = -1;
        if (sp < 0) sp = GetPrivateProfileIntA("Debug", "SlingProbe", 0, ConfigPath());
        bool c = sp > 0;
        if (ImGui::Checkbox("Sling walk probe log", &c)) {
            sp = c ? 1 : 0;
            WritePrivateProfileStringA("Debug", "SlingProbe", c ? "1" : "0", ConfigPath());
        }
        menu::Help("Logs the sling walk 10 times a second (slingprobe in ptlefix.log): his speed, the step's angle from where he\n"
                   "faces, forwards or backwards (and each switch), how far the legs are turned, the blend, the walk cycle,\n"
                   "and the waist: how far the lower spine, the chest and the legs are turned from the hips, in the aim's\n"
                   "own pose and after the walk is put on. Turn it on, walk with the sling up where the waist breaks, send\n"
                   "ptlefix.log.");
    }
    if (ImGui::Button("Probe the water (4 s)")) ::water::Probe();
    menu::Help("Records 4 seconds of the water (waterprobe in ptlefix.log): every water surface (hi-res or classic, flowing,\n"
               "its wave grid, splashes queued, ripples), every ripple made or looked up and by whom (the raft, the eels,\n"
               "Harry's wake) and whether it was found, the stand-in splashes; and one frame's water draws with their\n"
               "shaders and textures, written next to the log as ptlefix_probe_water_<n>.bmp (wave height and normal, the\n"
               "reflection, the water texture). Stand where the problem shows, close the menu: [Debug] WaterProbe=1 in\n"
               "the ini does the same from outside (read every 1.5 s while water is on screen).");
    ImGui::SeparatorText("Maps");
    if (ImGui::Button("Play the developers' test map (gym)")) ::levels::TestMap();
    menu::Help("The developers' test level: flat grass with blocks marked in feet, for trying movement, jumps,\n"
               "graphics settings and plugins. Leave it by loading another map or a save.");
    static int pick = 0;
    ImGui::SetNextItemWidth(300 * menu::Scale());
    ImGui::Combo("##map", &pick, ::levels::kTitle, ::levels::kKnownCount);
    ImGui::SameLine();
    if (ImGui::Button("Load map")) ::levels::Request(::levels::kKnown[pick]);
    menu::Help("Jumps to any map by its internal name (a03 = the jungle, gym = the test map...). Progress is not\n"
               "saved on the way; story scripts may expect items or states you do not have yet.");
    static int pickU = 0;
    ImGui::SetNextItemWidth(300 * menu::Scale());
    ImGui::Combo("##unused", &pickU, ::levels::kUnusedTitle, ::levels::kUnusedCount);
    ImGui::SameLine();
    if (ImGui::Button("Load unused map")) ::levels::Request(::levels::kUnused[pickU]);
    ImGui::SameLine();
    if (ImGui::Button("Repair and load##u")) {
        levelrepair::Start(::levels::kUnused[pickU]);
        ::levels::Request(::levels::kUnused[pickU]);
    }
    RepairLine(::levels::Hash(::levels::kUnused[pickU]), false);
    menu::Help("Levels that ship in the game's files but that no story script loads: development versions of\n"
               "known areas (a03b, s01a, c01a...) and cut ones (47508760: jungle ruins with plane wreckage).\n"
               "They are as the developers left them: some may have no start point or crash; save first.\n"
               "Repair and load: when the level crashes, the object it crashed in is noted and left out, and the\n"
               "game starts itself again straight into the level, until it loads and stays up (12 tries at most).\n"
               "What was left out stays out on every load (mods\\repair); \"Put them back\" undoes it.");
    {
        static int built = -1;  // the level description is made at start-up: built later = next start
        if (built < 0) built = resmod::Exists("Levels", ::levels::Hash(::levels::kExtended)) ? 1 : 0;
        ImGui::BeginDisabled(built != 1);
        if (ImGui::Button("Play ptfextended (cut content)")) ::levels::Request(::levels::kExtended);
        ImGui::EndDisabled();
        if (built != 1) {
            ImGui::SameLine();
            ImGui::TextDisabled("not built: launcher > Levels > Build ptfextended, then start the game");
        }
        menu::Help("ptfextended: a debug map of its own with what the game cut, built from your game files by the launcher\n"
                   "(Levels > Build ptfextended) on the ruins of the developers' test level \"0 - justin\". Around the start point:\n"
                   "the mole, an enemy that throws dynamite (only in the unused Sled Run variant, with his voice lines and his\n"
                   "cutscene's files), the save point object (only in the test level \"0 - jacobm\"), and a giant torch flame and\n"
                   "lightning sparks only the Xbox prototype's levels use.");
    }

    if (protolevels::Count() > 0) {
        static int pickP = 0;
        static std::vector<std::string> titles;
        if (titles.size() != static_cast<size_t>(protolevels::Count())) {
            titles.clear();
            for (int i = 0; i < protolevels::Count(); ++i)
                titles.push_back(std::string(::levels::NameOf(protolevels::Original(i))) +
                                 (levelrepair::KnownIssue(protolevels::Original(i), true) ? "  (!)" : ""));
        }
        if (pickP >= static_cast<int>(titles.size())) pickP = 0;
        ImGui::SetNextItemWidth(300 * menu::Scale());
        if (ImGui::BeginCombo("##proto", titles[static_cast<size_t>(pickP)].c_str())) {
            for (int i = 0; i < static_cast<int>(titles.size()); ++i)
                if (ImGui::Selectable((titles[static_cast<size_t>(i)] + "##p" + std::to_string(i)).c_str(), i == pickP)) pickP = i;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Load prototype version")) protolevels::Play(pickP);
        ImGui::SameLine();
        if (ImGui::Button("Repair and load##p")) {
            // the level's internal name, for the restarts' BootMap
            const char* t = titles[static_cast<size_t>(pickP)].c_str();
            char name[32];
            int n = 0;
            while (t[n] && t[n] != ' ' && n < 31) name[n] = t[n], ++n;
            name[n] = 0;
            levelrepair::Start((std::string("proto:") + name).c_str());
            protolevels::Play(pickP);
        }
        RepairLine(protolevels::Original(pickP), true);
        menu::Help("The level as it was in the November 2003 Xbox prototype (imported with the launcher: Mods > From the Xbox\n"
                   "prototype > Import its levels). Layouts, lighting, objects and scripts are the prototype's, a year before\n"
                   "release; some may be unfinished or crash: save first. It is played in place of the PC's level until another level loads\n"
                   "(then the PC's is back). Don't save the game while in it.");
    } else {
        ImGui::TextDisabled("Prototype levels: import them with the launcher (Mods > From the Xbox prototype).");
    }

}

void Tab() {
    ImGui::SeparatorText("Saving");
    if (ImGui::Button("Save the game here")) ::dev::RequestSaveHere();
    menu::Help("Opens the game's own save screen anywhere, as a save point does: your progress (items, treasures,\n"
               "story) is saved. Like the game's own saves, loading it starts you at the area's entrance. Close\n"
               "this menu first; only in normal play with Harry standing on the ground.");
    if (const char* m = ::dev::SaveHereMessage(); m && *m) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", m);
    }
    ImGui::SeparatorText("Camera");
    ImGui::SetNextItemWidth(260 * menu::Scale());
    ImGui::SliderFloat("Camera distance", &g_camDistance, 0.25f, 4.0f, "%.2fx");
    if (ImGui::IsItemDeactivatedAfterEdit()) SaveCamera();
    menu::Help("Multiplies the follow camera's distance from Harry (the zoom keys change it too, 0.25x to 4x).");
    {
        bool fixed = g_cfg.cameraDistance >= 3.0f;
        if (ImGui::Checkbox("Same camera distance everywhere", &fixed)) g_cfg.cameraDistance = fixed ? 14.0f : 0.0f;
        menu::Help("The game sets its own distance for each area and camera volume, so the camera jumped from close to far\n"
                   "between places. On: one distance everywhere (below), times the zoom. Cutscenes keep their own cameras.");
        if (fixed) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(160 * menu::Scale());
            ImGui::SliderFloat("##camdist", &g_cfg.cameraDistance, 4.0f, 30.0f, "%.1f units");
        }
    }

    ImGui::SeparatorText("Momentum movement");
    ImGui::Checkbox("Momentum and bunnyhopping", &g_cfg.bhop);
    menu::Help("Quake / CPMA movement on Harry's own movement code: speed is kept in the air, strafing builds it,\n"
               "jumping on landing keeps it, and every move (attacks, shield, double jump, roll, Super Run, water)\n"
               "carries it. Standing and walking jumps still platform like the original.");
    if (g_cfg.bhop) {
        const float w = 200 * menu::Scale();
        ImGui::Indent();
        ImGui::Checkbox("Quake ground movement", &g_cfg.bhopGroundModel);
        menu::Help("Quake's PM_Friction + PM_Accelerate on the ground instead of the game's slow easing: snappier\n"
                   "starts and stops, and the friction that a jump on the landing frame skips.");
        if (g_cfg.bhopGroundModel) {
            ImGui::SetNextItemWidth(w);
            ImGui::SliderFloat("Ground accelerate", &g_cfg.bhopGroundAccel, 1.0f, 20.0f, "%.1f");
            menu::Help("pm_accelerate: Quake 10, CPMA 15, CS:GO 5.5.");
            ImGui::SetNextItemWidth(w);
            ImGui::SliderFloat("Ground friction", &g_cfg.bhopFriction, 0.0f, 10.0f, "%.1f");
            menu::Help("pm_friction: Quake 6, Source 4. Only the frames Harry stands on the ground pay it.");
            ImGui::SetNextItemWidth(w);
            ImGui::SliderFloat("Stop speed (x run)", &g_cfg.bhopStopSpeed, 0.0f, 1.0f, "%.3f");
            menu::Help("pm_stopspeed: below this speed friction works as if at this speed (100 of 320 = 0.3125).");
            bool glide = g_cfg.glideSpeed > 0.01f;
            if (ImGui::Checkbox("Momentum glide", &glide)) g_cfg.glideSpeed = glide ? 1.3f : 0.0f;
            menu::Help("Once Harry is fast enough (faster than his run, from hops, the double jump, a slope or the roll), the\n"
                       "ground friction almost goes away: his momentum carries him on by itself with no key held, and he\n"
                       "coasts until something stops him or he slows below the glide speed.");
            if (glide) {
                ImGui::SetNextItemWidth(w);
                ImGui::SliderFloat("Glide from (x run)", &g_cfg.glideSpeed, 1.05f, 3.0f, "%.2f");
                ImGui::SetNextItemWidth(w);
                ImGui::SliderFloat("Glide friction", &g_cfg.glideFriction, 0.0f, 1.0f, "%.2f");
                menu::Help("How much of the ground friction is kept while gliding: 0 = none (he never slows on flat ground).");
            }
        }
        ImGui::Checkbox("Air strafing", &g_cfg.bhopAirStrafe);
        menu::Help("The air formulas below. Off: speed is only kept, and steering follows the direction held.");
        if (g_cfg.bhopAirStrafe) {
            const char* models[] = {"Source", "Quake / CPMA"};
            ImGui::SetNextItemWidth(w);
            ImGui::Combo("Air movement", &g_cfg.bhopAirModel, models, 2);
            menu::Help("Source (Half-Life 2 / Counter-Strike AirAccelerate): nothing slows you in the air and no key\n"
                       "needs holding to keep going; hold a side key and turn the camera the same way to gain speed.\n"
                       "Quake / CPMA: forward + side while turning strafe-jumps, forward alone turns your speed toward\n"
                       "the camera (air control), back brakes.");
            if (g_cfg.bhopAirModel == 0) {
                ImGui::SetNextItemWidth(w);
                ImGui::SliderFloat("Air accelerate", &g_cfg.bhopAirAccel, 1.0f, 100.0f, "%.0f");
                menu::Help("sv_airaccelerate: Source 10, bunnyhop servers 100.");
            } else {
                ImGui::SetNextItemWidth(w);
                ImGui::SliderFloat("Air accelerate", &g_cfg.bhopQAirAccel, 0.0f, 10.0f, "%.1f");
                menu::Help("pm_airaccelerate (Quake and CPMA 1).");
                ImGui::SetNextItemWidth(w);
                ImGui::SliderFloat("Air brake", &g_cfg.bhopQAirStop, 0.0f, 10.0f, "%.1f");
                menu::Help("cpm_airstopaccelerate (2.5): acceleration when pulling against your motion.");
                ImGui::SetNextItemWidth(w);
                ImGui::SliderFloat("Side strafe accelerate", &g_cfg.bhopQStrafeAccel, 0.0f, 150.0f, "%.0f");
                menu::Help("cpm_strafeaccelerate (70): sideways keys alone.");
                ImGui::SetNextItemWidth(w);
                ImGui::SliderFloat("Air control", &g_cfg.bhopQAirControl, 0.0f, 300.0f, "%.0f");
                menu::Help("cpm_aircontrol (150): forward alone turns the velocity toward the camera. 0 = off.");
            }
            ImGui::SetNextItemWidth(w);
            ImGui::SliderFloat("Strafe wish speed", &g_cfg.bhopAirCap, 0.5f, 15.0f, "%.1f");
            menu::Help("The air speed cap of side strafing (Source and CPMA: 30 of 320 = 2.06 here).");
            ImGui::Checkbox("Game air control below run speed", &g_cfg.bhopAirControl);
            menu::Help("Standing and walking jumps keep the game's own air steering (fading out toward run speed), so\n"
                       "ordinary platforming still reaches its ledges. Off: the formulas at every speed.");
        } else {
            ImGui::SetNextItemWidth(w);
            ImGui::SliderFloat("Air steering at speed", &g_cfg.bhopAirTurn, 0.0f, 6.0f, "%.1f rad/s");
        }
        {
            bool unlimited = g_cfg.bhopMaxSpeed <= 0.5f;
            if (ImGui::Checkbox("No top speed", &unlimited)) g_cfg.bhopMaxSpeed = unlimited ? 0.0f : 3.0f;
            menu::Help("Like Quake and Source: strafing can build speed without limit (default).");
            if (!unlimited) {
                ImGui::SetNextItemWidth(w);
                ImGui::SliderFloat("Top speed (x run)", &g_cfg.bhopMaxSpeed, 1.0f, 20.0f, "%.1f");
            }
        }
        ImGui::SeparatorText("Hops");
        ImGui::Checkbox("Hold Jump to hop", &g_cfg.bhopAutoHop);
        menu::Help("Holding Jump through a landing at run speed or faster jumps again on the landing frame (CPMA's\n"
                   "auto-hop). Tapping Jump in the air is still the double jump.");
        ImGui::SetNextItemWidth(w);
        ImGui::SliderFloat("Jump buffer", &g_cfg.bhopJumpBuffer, 0.0f, 0.4f, "%.2f s");
        menu::Help("A Jump press this long before landing re-jumps on the landing frame. Presses in the air after the\n"
                   "double jump are always queued for the landing.");
        ImGui::SetNextItemWidth(w);
        ImGui::SliderFloat("Hop window", &g_cfg.bhopWindow, 0.05f, 0.6f, "%.2f s");
        menu::Help("How long after landing a jump is still a hop (no crouch; queued presses still count). The speed\n"
                   "is what the ground friction left.");
        ImGui::Checkbox("Skip the crouch before hops", &g_cfg.bhopInstantHop);
        ImGui::SetNextItemWidth(w);
        ImGui::SliderFloat("Hop press window", &g_cfg.bhopLateWindow, 0.0f, 0.3f, g_cfg.bhopLateWindow > 0 ? "%.2f s" : "off");
        menu::Help("Off (default): a Jump press in the air is always the double jump when one is left. Above 0: a press\n"
                   "this close to the jump's expected end is saved for the hop instead (estimated from the animation).");
        ImGui::SeparatorText("Abilities");
        ImGui::Checkbox("Double jump redirects", &g_cfg.bhopDoubleRedirect);
        menu::Help("The double jump turns your whole speed toward the direction you hold: a sharp turn mid-hop.");
        ImGui::Checkbox("Rolls keep momentum", &g_cfg.bhopRollMomentum);
        ImGui::Checkbox("Roll-jumps", &g_cfg.bhopRollJump);
        menu::Help("Jump while ball-rolling is the game's own ball hop (you stay in the roll until you let go of\n"
                   "Crouch). Letting go of Crouch in the air after a ball hop leaves the roll with its speed plus the\n"
                   "boost.");
        ImGui::SetNextItemWidth(w);
        ImGui::SliderFloat("Roll-jump boost", &g_cfg.bhopRollJumpBoost, 0.0f, 0.5f, "%.2f");
        ImGui::Checkbox("Air dash (Super Run in the air)", &g_cfg.bhopAirDash);
        ImGui::SetNextItemWidth(w);
        ImGui::SliderFloat("Air dash boost", &g_cfg.bhopAirDashBoost, 0.0f, 1.0f, "%.2f");
        ImGui::SetNextItemWidth(w);
        ImGui::SliderFloat("Speed jump height", &g_cfg.bhopSpeedJump, 0.0f, 2.0f, "%.2f");
        menu::Help("Extra jump height per run speed of extra speed (0.5: twice run speed = 1.5x height).");
        ImGui::SeparatorText("Arcade extras (not Quake)");
        ImGui::SetNextItemWidth(w);
        {
            static const char* modes[] = {"Fraction of the speed", "Half-Life 2 (x run speed)"};
            ImGui::SetNextItemWidth(w);
            ImGui::Combo("Hop boost", &g_cfg.bhopHopBoostMode, modes, 2);
        }
        ImGui::SetNextItemWidth(w);
        ImGui::SliderFloat("Speed gained per hop", &g_cfg.bhopHopBoost, 0.0f, 1.0f, "%.2f");
        menu::Help("Half-Life 2 (default): every chained hop adds this much of the run speed, like HL2's jump boost\n"
                   "(0.1 = its sprint jump, 0.5 = its walk jump, 1.0 = a full run speed per hop). Fraction: the speed\n"
                   "grows by this share per hop. 0: speed only comes from strafing, like Quake.");
        if (g_cfg.bhopHopBoost > 0) {
            ImGui::SetNextItemWidth(w);
            ImGui::SliderFloat("Double-jump combo", &g_cfg.bhopDoubleBoost, 1.0f, 5.0f, "x%.1f");
            ImGui::SetNextItemWidth(w);
            ImGui::SliderFloat("Roll / dash combo", &g_cfg.bhopRollBoost, 1.0f, 5.0f, "x%.1f");
        }
        ImGui::Unindent();
    }

    ImGui::SeparatorText("Tips");
    ImGui::Checkbox("Tip boxes for the new controls", &g_cfg.tutorials);
    menu::Help("The game's own hint box explains each Expanded Edition control the first time it matters (hopping, air\n"
               "strafing, roll jumps, the air dash, climbing vines while swinging). Each shows once.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Show the tips again")) ::tutorials::ResetSeen();

    ImGui::SeparatorText("Vines");
    ImGui::Checkbox("Climb vines while swinging", &g_cfg.vineClimb);
    menu::Help("On a swinging vine, up/down pump the swing; the game only lets you climb once the vine is still.\n"
               "Holding the button below stops the swing so up/down climb right away.");
    {
        static const char* names[] = {"Crouch", "Run", "Sneak", "Look", "No button (up/down always climb)"};
        static const int bits[] = {0x10, 0x20, 0x02, 0x01, 0};
        int cur = 0;
        for (int i = 0; i < 5; ++i)
            if (g_cfg.vineClimbButton == bits[i]) cur = i;
        ImGui::SetNextItemWidth(260 * menu::Scale());
        if (ImGui::Combo("Vine climb button (controller)", &cur, names, 5)) g_cfg.vineClimbButton = bits[cur];
        menu::Help("For a controller: any of the game's own actions. On the keyboard the climb key\n"
                   "(Controls tab > Vines) does this too.");
    }
    ImGui::TextDisabled("Climbing keys (hold a key + W / S): Controls tab > Vines.");

    ImGui::SeparatorText("Water");
    ImGui::Checkbox("Keep momentum in water", &g_cfg.waterMomentum);
    menu::Help("Harry keeps the speed he hits the water with and glides on, steering as he swims, instead of\n"
               "stopping dead. The swim strokes take over once he is slower than them.");
    if (g_cfg.waterMomentum) {
        ImGui::SetNextItemWidth(200 * menu::Scale());
        ImGui::SliderFloat("Water glide", &g_cfg.waterGlide, 0.3f, 6.0f, "%.1f s to half speed");
    }

    ImGui::SeparatorText("Harry");
    ImGui::TextDisabled("The developers' tuning values. Changes apply immediately.");
    for (const Nice& n : kMovement) {
        const int i = Find(n.name);
        if (i >= 0) Row(i, n.label, n.lo, n.hi, n.help);
    }
    ImGui::Spacing();
    if (ImGui::Button("Reset all to the game's defaults")) {
        for (int i = 0; i < kCount; ++i) {
            if (Changed(i)) {
                Put(i, g_default[i]);
                SaveVar(i);
            }
        }
        g_camDistance = 1.0f;
        SaveCamera();
        g_applyPending = true;
    }
    if (ImGui::CollapsingHeader("All variables (d:\\tweak.txt)")) {
        ImGui::TextDisabled("Names as in the game's source. Camera values are reset by each area.");
        for (int i = 0; i < kCount; ++i) {
            const float d = g_default[i];
            const float span = std::fabs(d) > 1e-3f ? std::fabs(d) * 3.0f : 1.0f;
            Row(i, kVars[i].name, d < 0 ? d - span : 0.0f, std::fabs(d) + span, nullptr);
        }
    }
}

}  // namespace
void TestingAndMaps() { DrawTestingAndMaps(); }

// on the game thread, once per frame (PCController::Update hook)
void OnGameFrame() {
    // 0.62: entering a level from the book (a save loaded, a new game) starts at the saved zoom again, 1.0x unless
    // set in the menu; the zoom keys' changes last for that session of play only
    static bool wasIn = true;
    const bool in = ::levels::InLevel();
    if (in && !wasIn) g_camDistance = g_camDistanceSaved;
    wasIn = in;
    if (!g_applyPending) return;
    g_applyPending = false;
    reinterpret_cast<void(__cdecl*)()>(0x4CBB70)();
}

void Install() {
    const char* ini = ConfigPath();
    int n = 0;
    for (int i = 0; i < kCount; ++i) {
        g_default[i] = Get(i);
        char buf[32];
        GetPrivateProfileStringA("Tuning", kVars[i].name, "", buf, sizeof(buf), ini);
        if (buf[0]) {
            Put(i, static_cast<float>(atof(buf)));
            LOG("tuning: %s = %g (default %g)", kVars[i].name, Get(i), g_default[i]);
            ++n;
        }
    }
    char buf[32];
    GetPrivateProfileStringA("Camera", "Distance", "1.0", buf, sizeof(buf), ini);  // 0.62: the game's (was 0.85)
    g_camDistance = static_cast<float>(atof(buf));
    if (!(g_camDistance >= 0.25f && g_camDistance <= 4.0f)) g_camDistance = 1.0f;
    g_camDistanceSaved = g_camDistance;
    LOG("tuning: %d variable(s) changed, camera distance %.2fx", n, g_camDistance);
    menu::AddTab("Gameplay", Tab);
}

}  // namespace tuning
