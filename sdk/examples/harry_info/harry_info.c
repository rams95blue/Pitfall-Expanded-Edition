/*
 * Example ptlefix plugin: a "Harry info" tab in the F1 menu with Harry's live state, speed and
 * position, and a jump-height multiplier that is saved in ptlefix.ini.
 *
 * Build (MinGW-w64 on Linux or Windows):
 *   i686-w64-mingw32-gcc -O2 -shared -static -I../.. harry_info.c -o harry_info.dll
 * or with MSVC (x86 tools prompt):
 *   cl /O2 /LD /MT /I..\.. harry_info.c /Fe:harry_info.dll
 * then copy harry_info.dll to Game\mods\plugins\.
 */
#include <string.h>

#include "ptlefix_sdk.h"

static const PtleApi* api;
static float baseJump;        /* the game's own _jumpHeight, read once at start */
static float jumpMul = 1.0f;  /* our setting */
static int applied = 0;       /* jumpMul written since the last change */
static unsigned frames;       /* presented frames, to show OnPresent */

#define SECTION "Plugin.HarryInfo"

static float ReadF(uintptr_t a) { float v; memcpy(&v, (const void*)a, 4); return v; }

static void Tick(void* user) {
    (void)user;
    /* the developer tweak variable is plain data: write it whenever our setting changes */
    if (!applied) {
        float v = baseJump * jumpMul;
        api->Write(PTLE_ADDR_JUMP_HEIGHT, &v, sizeof(v));
        applied = 1;
    }
}

static void Present(void* user) {
    (void)user;
    ++frames;
}

static void Tab(void* user) {
    const char* h;
    (void)user;
    api->Separator("Harry");
    h = (const char*)api->Harry();
    if (!h) {
        api->Text("No player right now (menu or loading).");
    } else {
        const float* pos = (const float*)(h + PTLE_HARRY_POS);
        api->Text("State %d, %.2f s in it", *(const short*)(h + PTLE_HARRY_STATE), *(const float*)(h + PTLE_HARRY_TIME_IN_STATE));
        api->Text("Speed %.2f (run speed %.1f)", *(const float*)(h + PTLE_HARRY_SPEED), ReadF(PTLE_ADDR_MAX_GROUND_SPD));
        api->Text("Position %.1f  %.1f  %.1f", pos[0], pos[1], pos[2]);
    }
    api->Separator("Jumping");
    if (api->SliderFloat("Jump height x", &jumpMul, 0.5f, 3.0f)) {
        applied = 0;
        api->IniSetFloat(SECTION, "JumpHeight", jumpMul);
    }
    if (api->Button("Reset")) {
        jumpMul = 1.0f;
        applied = 0;
        api->IniSetFloat(SECTION, "JumpHeight", jumpMul);
    }
    api->Separator(NULL);
    api->Text("Frames presented: %u  (example plugin, sdk/examples/harry_info)", frames);
}

PTLE_EXPORT int PtlePluginInit(const PtleApi* a) {
    if (a->sdkVersion < 1) return 1;
    api = a;
    baseJump = ReadF(PTLE_ADDR_JUMP_HEIGHT);
    if (!(baseJump > 0.1f && baseJump < 100.0f)) {
        api->Log("unexpected _jumpHeight %.3f: not this game build? not loading", baseJump);
        return 2;
    }
    jumpMul = api->IniGetFloat(SECTION, "JumpHeight", 1.0f);
    api->OnTick(Tick, NULL);
    api->OnPresent(Present, NULL);
    api->AddMenuTab("Harry info", Tab, NULL);
    api->Log("ready, jump height %.2f x %.2f", baseJump, jumpMul);
    return 0;
}
