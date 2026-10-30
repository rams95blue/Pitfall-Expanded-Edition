#include "testmode.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "log.h"

namespace testmode {
namespace {

struct Saved {  // the player's values of everything test mode touches
    bool ao, bloom, grading, shafts, sharpen, dof, torch, waterShader, jiggle, headLook, chest, glute, thigh, belly;
    int fxaa;
    float draw, object;
};
bool g_on = false;
bool g_keep[kCount] = {};
Saved g_saved = {};

const char* const kNames[kCount] = {"Ambient occlusion", "Post effects (bloom, shafts, grading, sharpen, DOF)", "Post anti-aliasing (FXAA / SMAA)",
                                    "Torch and dynamite light", "Hi-res water shader", "Longer draw distances", "Body physics and head look"};
const char* const kKeys[kCount] = {"ao", "post", "aa", "torch", "water", "distance", "body"};

void Capture(const FixConfig& c, Saved& s) {
    s = {c.ao, c.bloom, c.colorGrading, c.sunShafts, c.sharpen, c.dof, c.torchLight, c.waterShader, c.jiggle, c.headLook,
         c.chestJiggle, c.gluteJiggle, c.thighJiggle, c.bellyJiggle, c.fxaa, c.drawDistance, c.objectDistance};
}
void Restore(FixConfig& c, const Saved& s) {
    c.ao = s.ao, c.bloom = s.bloom, c.colorGrading = s.grading, c.sunShafts = s.shafts, c.sharpen = s.sharpen, c.dof = s.dof;
    c.torchLight = s.torch, c.waterShader = s.waterShader, c.jiggle = s.jiggle, c.headLook = s.headLook;
    c.chestJiggle = s.chest, c.gluteJiggle = s.glute, c.thighJiggle = s.thigh, c.bellyJiggle = s.belly;
    c.fxaa = s.fxaa, c.drawDistance = s.draw, c.objectDistance = s.object;
}
// the test values: what is not kept is off (or the game's own), what is kept is the player's
void Apply(FixConfig& c) {
    Restore(c, g_saved);
    if (!g_keep[kAO]) c.ao = false;
    if (!g_keep[kPost]) c.bloom = c.colorGrading = c.sunShafts = c.sharpen = c.dof = false;
    if (!g_keep[kAA]) c.fxaa = 0;
    if (!g_keep[kTorch]) c.torchLight = false;
    if (!g_keep[kWater]) c.waterShader = false;
    if (!g_keep[kDistance]) c.drawDistance = c.objectDistance = 1.0f;
    if (!g_keep[kBody]) c.jiggle = c.headLook = c.chestJiggle = c.gluteJiggle = c.thighJiggle = c.bellyJiggle = false;
}

}  // namespace

const char* Name(Feature f) { return f >= 0 && f < kCount ? kNames[f] : "?"; }
const char* Key(Feature f) { return f >= 0 && f < kCount ? kKeys[f] : "?"; }
bool Active() { return g_on; }
bool Keep(Feature f) { return f >= 0 && f < kCount && g_keep[f]; }

void SetKeep(Feature f, bool keep) {
    if (f < 0 || f >= kCount || g_keep[f] == keep) return;
    g_keep[f] = keep;
    if (g_on) Apply(g_cfg);
}

void Set(bool on) {
    if (on && !g_on) Capture(g_cfg, g_saved);
    if (!on && g_on) Restore(g_cfg, g_saved);
    g_on = on;
    if (on) Apply(g_cfg);
    std::string keep;
    for (int i = 0; i < kCount; ++i)
        if (g_keep[i]) keep += std::string(keep.empty() ? "" : ",") + kKeys[i];
    LOG("testmode: %s%s%s", on ? "on" : "off", on && !keep.empty() ? ", keeping " : "", on ? keep.c_str() : "");
}

void UserValues(FixConfig& c) {
    if (g_on) Restore(c, g_saved);
}

void Only(const char* keys) {
    for (int i = 0; i < kCount; ++i) g_keep[i] = keys && std::strstr(keys, kKeys[i]) != nullptr;
    if (g_on) Apply(g_cfg);
    else Set(true);
}

void AfterLoad() {  // LoadConfig: the first time read the switch, later (reload) re-apply on the new values
    static bool first = true;
    if (first) {
        first = false;
        Load();
    } else if (g_on) {
        Capture(g_cfg, g_saved);
        Apply(g_cfg);
    }
}

void Load() {
    char buf[128];
    GetPrivateProfileStringA("Debug", "TestKeep", "", buf, sizeof(buf), ConfigPath());
    for (int i = 0; i < kCount; ++i) g_keep[i] = std::strstr(buf, kKeys[i]) != nullptr;
    // in the game only (the launcher shows and saves the player's own settings)
    char exe[MAX_PATH] = "";
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    const bool launcher = std::strstr(exe, "Launcher") != nullptr || std::strstr(exe, "Setup") != nullptr;
    if (!launcher && GetPrivateProfileIntA("Debug", "TestMode", 0, ConfigPath()) && g_cfg.devFeatures) Set(true);
}

void Save() {
    std::string keep;
    for (int i = 0; i < kCount; ++i)
        if (g_keep[i]) keep += std::string(keep.empty() ? "" : ",") + kKeys[i];
    WritePrivateProfileStringA("Debug", "TestMode", g_on ? "1" : "0", ConfigPath());
    WritePrivateProfileStringA("Debug", "TestKeep", keep.c_str(), ConfigPath());
}

}  // namespace testmode
