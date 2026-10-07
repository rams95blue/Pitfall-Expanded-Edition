/*
 * ptlefix plugin SDK
 *
 * A plugin is a 32-bit Windows DLL in Game\mods\plugins\. ptlefix loads every DLL there when the
 * game starts (on the game's main thread, before the window and the Direct3D device exist) and
 * calls its exported PtlePluginInit with this API table. From there a plugin can patch and hook
 * the game, run code every game tick or every frame, and add its own tab to the F1 menu.
 *
 *   #include "ptlefix_sdk.h"
 *   PTLE_EXPORT int PtlePluginInit(const PtleApi* api) {
 *       if (api->sdkVersion < 1) return 1;            // too old a host
 *       api->Log("hello from my plugin");
 *       api->AddMenuTab("My mod", DrawTab, NULL);
 *       return 0;                                      // 0 = loaded
 *   }
 *
 * Plain C, so any compiler that makes 32-bit Windows DLLs works (MSVC with /MT, or MinGW-w64
 * i686 with -static). All function pointers use the default (cdecl) calling convention.
 *
 * The game image is always at 0x400000 (no ASLR), so game addresses are constants. Names and
 * addresses: symbols/ptle_pc_full.csv, docs/engine-notes.md, and the decompiled source
 * (tools/re/export_decomp.py). Always check bytes (MatchesHex) before patching code: a mismatch
 * means a different exe build, and the plugin should then do nothing.
 *
 * Compatibility: new functions are only ever appended to PtleApi. Check api->size (or
 * sdkVersion) before using anything newer than the version you built against.
 */
#ifndef PTLEFIX_SDK_H
#define PTLEFIX_SDK_H

#include <stddef.h>
#include <stdint.h>

#define PTLE_SDK_VERSION 1

#ifdef __cplusplus
#define PTLE_EXPORT extern "C" __declspec(dllexport)
extern "C" {
#else
#define PTLE_EXPORT __declspec(dllexport)
#endif

typedef void (*PtleCallback)(void* user);

typedef struct PtleApi {
    uint32_t sdkVersion;          /* PTLE_SDK_VERSION of the running ptlefix */
    uint32_t size;                /* sizeof(PtleApi) in the running ptlefix */
    const char* ptlefixVersion;   /* "0.11.0" */
    const char* gameDir;          /* folder of the game exe, with a trailing backslash */
    const char* pluginDir;        /* Game\mods\plugins\ */

    /* ---- logging: one line in ptlefix.log, prefixed with the plugin's file name */
    void (*Log)(const char* fmt, ...);

    /* ---- memory and code */
    int (*MatchesHex)(uintptr_t addr, const char* hex);        /* "55 8B EC ?? 51": 1 if equal */
    int (*Write)(uintptr_t addr, const void* data, size_t size); /* unprotects code/data, 1 = ok */
    /* Replace the target of an `E8 rel32` call at callSite. 1 = ok */
    int (*RedirectCall)(uintptr_t callSite, const void* to);
    /* Detour a function: prologueHex must be whole instructions (at least 5 bytes, no relative
       jumps/calls). Returns a trampoline that runs the original, or NULL. */
    void* (*Detour)(uintptr_t fn, const char* prologueHex, const void* to);
    /* Replace one slot of a COM object's vtable (e.g. the IDirect3DDevice9). Returns the old one. */
    void* (*VtableSwap)(void* comObject, size_t slot, void* replacement);

    /* ---- events (any number of plugins may register; called in load order) */
    void (*OnTick)(PtleCallback cb, void* user);     /* game thread, once per game update */
    void (*OnPresent)(PtleCallback cb, void* user);  /* render thread, just before Present */
    /* A tab in the F1 menu. draw runs on the render thread while the tab is open; inside it
       use the widget functions below. */
    void (*AddMenuTab)(const char* name, PtleCallback draw, void* user);

    /* ---- game state */
    void* (*Harry)(void);        /* EIHarry*, NULL when there is no player (menus, loading) */
    void* (*Device)(void);       /* IDirect3DDevice9*, NULL before it exists */
    float (*DeltaTime)(void);    /* seconds of game time in the current update */

    /* ---- menu widgets (only inside an AddMenuTab draw callback). Return 1 when changed/pressed. */
    void (*Text)(const char* fmt, ...);
    int (*Checkbox)(const char* label, int* value);
    int (*SliderFloat)(const char* label, float* value, float min, float max);
    int (*SliderInt)(const char* label, int* value, int min, int max);
    int (*Button)(const char* label);
    void (*SameLine)(void);
    void (*Separator)(const char* title);  /* NULL: a plain line */

    /* ---- settings in ptlefix.ini (use your own section, e.g. "Plugin.MyMod"). Set* write the file. */
    int (*IniGetInt)(const char* section, const char* key, int def);
    float (*IniGetFloat)(const char* section, const char* key, float def);
    void (*IniSetInt)(const char* section, const char* key, int value);
    void (*IniSetFloat)(const char* section, const char* key, float value);
} PtleApi;

/* Exported by the plugin. Return 0 when loaded; anything else unloads the DLL again. */
typedef int (*PtlePluginInit_t)(const PtleApi* api);

/* A few stable game addresses (US retail PC build, 2004-09-08). More in symbols/. */
#define PTLE_ADDR_HARRY_PTR      0x00917034u /* EIHarry* g_pHarry */
#define PTLE_HARRY_VEL_X         0x330       /* float, ground plane (world Z is up) */
#define PTLE_HARRY_VEL_Y         0x334
#define PTLE_HARRY_SPEED         0x344       /* float, |velocity| */
#define PTLE_HARRY_TIME_IN_STATE 0x3D0       /* float */
#define PTLE_HARRY_STATE         0x3DC       /* int16, docs/harry_states.txt */
#define PTLE_HARRY_POS           0x870       /* float[3] */
#define PTLE_ADDR_JUMP_HEIGHT    0x008EDFA8u /* float _jumpHeight (developer tweak variable) */
#define PTLE_ADDR_MAX_GROUND_SPD 0x008EDF9Cu /* float _maxGroundSpeed */

#ifdef __cplusplus
}
#endif
#endif /* PTLEFIX_SDK_H */
