// Test mode ([Debug] TestMode, F1 > Debug): one switch that turns the Expanded Edition's graphics
// additions off for a test, keeping only the ones under test, so the frame rate is not spent on the
// rest. The player's own settings are kept aside and come back when it is switched off; saving the
// settings while it is on writes the player's values, never the test's.
#pragma once
#include "config.h"

namespace testmode {

enum Feature {
    kAO,          // ambient occlusion
    kPost,        // bloom, sun shafts, grading, sharpening, depth of field
    kAA,          // FXAA / SMAA
    kTorch,       // torch and dynamite light
    kWater,       // the improved hi-res water shader
    kDistance,    // longer draw / object distances (back to the game's)
    kBody,        // jiggle bones, soft bodies, head look
    kCount
};

const char* Name(Feature f);
const char* Key(Feature f);  // for [Debug] TestKeep (comma separated)

bool Active();
bool Keep(Feature f);
void SetKeep(Feature f, bool keep);
void Set(bool on);              // switch (re-applies when already on and the keep list changed)
void Load();                    // [Debug] TestMode / TestKeep, at startup
void AfterLoad();               // LoadConfig's end: the first time Load(), later re-applies on the new values
void Save();                    // writes [Debug] TestMode / TestKeep
void UserValues(FixConfig& c);  // the player's own values of what test mode changed (for SaveConfig)
// for the test tools: keep only `keys` (comma separated, e.g. "torch" or "ao,post"), switch on
void Only(const char* keys);

}  // namespace testmode
