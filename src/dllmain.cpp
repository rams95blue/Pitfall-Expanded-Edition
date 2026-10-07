// ptlefix — loaded by the game as dinput8.dll (it imports DirectInput8Create).
//
// Load order matters: the exe is PECompact-packed. Its stub decompresses all code first,
// then resolves imports in the order d3d9, DINPUT8, WINMM, DSOUND, binkw32, KERNEL32,
// USER32, GDI32, ADVAPI32. So when our DllMain runs the game code is final and patchable,
// but USER32/KERNEL32 IAT slots are not yet filled -- which is why user32 calls are
// redirected at their call sites instead of through the IAT.
#include <windows.h>
#include <unknwn.h>
#include <d3d9.h>

#include <cstring>
#include <string>

#include "core/config.h"
#include "core/log.h"
#include "core/patch.h"
#include "core/reimpl.h"
#include "game/addresses.h"

#include "input/input.h"
#include "qol/graphics.h"

namespace desktop { void Install(); }
namespace audio { void Install(); }
namespace mousecam { void Install(); }
namespace anim { void Install(); }
namespace jiggle { void Install(); }
namespace tuning { void Install(); }
namespace cheats { void Install(); }
namespace bhop { void Install(); }
namespace framerate { void Install(); }
namespace mods { void Install(); }
namespace shadows { void Install(); }
namespace water { void Install(); }

namespace {

HMODULE g_self = nullptr;
HMODULE g_realDInput8 = nullptr;

std::string ExeDir() {
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    char* slash = std::strrchr(path, '\\');
    if (slash) slash[1] = 0;
    return path;
}

bool IsSupportedBuild() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (base != 0x400000) return false;
    // Check the image size before reading any game address (another exe may also load at 0x400000).
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->OptionalHeader.SizeOfImage != 0x569000) return false;
    // Signatures from the 2004-09-08 US retail build (packed or unpacked).
    return patch::MatchesHex(addr::Direct3DCreate9_thunk, "FF 25 BC 92 86 00") &&
           patch::MatchesHex(addr::CrtEntry, "6A 60 68 30 75 8C 00") &&
           patch::MatchesHex(addr::site_GameMain_SettingsLoad - 5, "68 48 4E 8A 00 E8");
}

void MakeDpiAware() {
    using Fn = BOOL(WINAPI*)();
    if (auto fn = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDPIAware"))) fn();
}

void Init() {
    const std::string dir = ExeDir();
    LoadConfig((dir + "ptlefix.ini").c_str());
    if (g_cfg.log) ptlelog::Open((dir + "ptlefix.log").c_str());
    LOG("ptlefix %s loaded into %p", PTLEFIX_VERSION, static_cast<void*>(GetModuleHandleA(nullptr)));
    LOG("config: %dx%d window=%d hz=%d msaa=%d af=%d widescreen=%d desktopFriendly=%d", g_cfg.width, g_cfg.height,
        g_cfg.windowMode, g_cfg.refreshRate, g_cfg.msaa, g_cfg.anisotropy, g_cfg.widescreen, g_cfg.desktopFriendly);
    if (!IsSupportedBuild()) {
        LOG("unsupported game build -- no patches applied (dinput8 proxy only)");
        return;
    }
    MakeDpiAware();
    g_gameAttached = true;
    const int n = reimpl::InstallAll();
    LOG("reimpl: %d functions replaced", n);
    mods::Install();  // before anything opens data files
    gfx::Install();
    desktop::Install();
    input::Install();
    audio::Install();
    mousecam::Install();
    anim::Install();
    jiggle::Install();
    tuning::Install();
    cheats::Install();
    bhop::Install();
    framerate::Install();
    shadows::Install();
    water::Install();
}

HMODULE RealDInput8() {
    if (!g_realDInput8) {
        char sys[MAX_PATH];
        GetSystemDirectoryA(sys, MAX_PATH);  // SysWOW64 for a 32-bit process on x64
        std::strcat(sys, "\\dinput8.dll");
        g_realDInput8 = LoadLibraryA(sys);
    }
    return g_realDInput8;
}

template <typename T>
T Real(const char* name) {
    HMODULE m = RealDInput8();
    return m ? reinterpret_cast<T>(GetProcAddress(m, name)) : nullptr;
}

}  // namespace

// ---------------------------------------------------------------- dinput8 exports
extern "C" HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE hinst, DWORD ver, REFIID riid, LPVOID* out, IUnknown* outer) {
    using Fn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, IUnknown*);
    auto fn = Real<Fn>("DirectInput8Create");
    return fn ? fn(hinst, ver, riid, out, outer) : E_FAIL;
}
extern "C" HRESULT WINAPI Proxy_DllCanUnloadNow() {
    auto fn = Real<HRESULT(WINAPI*)()>("DllCanUnloadNow");
    return fn ? fn() : S_FALSE;
}
extern "C" HRESULT WINAPI Proxy_DllGetClassObject(REFCLSID c, REFIID r, LPVOID* p) {
    auto fn = Real<HRESULT(WINAPI*)(REFCLSID, REFIID, LPVOID*)>("DllGetClassObject");
    return fn ? fn(c, r, p) : E_FAIL;
}
extern "C" HRESULT WINAPI Proxy_DllRegisterServer() {
    auto fn = Real<HRESULT(WINAPI*)()>("DllRegisterServer");
    return fn ? fn() : E_FAIL;
}
extern "C" HRESULT WINAPI Proxy_DllUnregisterServer() {
    auto fn = Real<HRESULT(WINAPI*)()>("DllUnregisterServer");
    return fn ? fn() : E_FAIL;
}

// Test hook: lets a standalone D3D9 host render the menu without the game (tools/overlay_host).
namespace overlay { void DebugAttach(IDirect3DDevice9*, HWND, IDirect3D9*, int tab); }
extern "C" __declspec(dllexport) void __cdecl PtlefixDebugAttach(IDirect3DDevice9* dev, HWND hwnd, IDirect3D9* d3d, int tab) {
    if (g_gameAttached) return;
    overlay::DebugAttach(dev, hwnd, d3d, tab);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        Init();
    }
    return TRUE;
}
