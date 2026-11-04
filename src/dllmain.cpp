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

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/config.h"
#include "core/laa.h"
#include "core/log.h"
#include "core/patch.h"
#include "core/reimpl.h"
#include "core/verbose.h"
#include "game/addresses.h"

#include "input/input.h"
#include "qol/diag.h"
#include "qol/graphics.h"
#include "qol/levelrepair.h"
#include "qol/protolevels.h"

namespace desktop { void Install(); }
namespace branding { void Install(); }
namespace audio { void Install(); }
namespace soundsafe { void Install(); }
namespace dsmix { void Install(); }
namespace enginelog { void Install(); }
namespace cutscenes { void Install(); }
namespace cinema { void Install(); }
namespace mousecam { void Install(); }
namespace anim { void Install(); }
namespace jiggle { void Install(); }
namespace tuning { void Install(); }
namespace cheats { void Install(); }
namespace bhop { void Install(); }
namespace sling { void Install(); }
namespace framerate { void Install(); }
namespace mods { void Install(); }
namespace movies { void Install(); }
namespace resmod { void Install(); }
namespace testscene { void Install(); }
namespace mapedit {
void Install();
void DropTemporary(const char* when);
}  // namespace mapedit
namespace shadows { void Install(); }
namespace water { void Install(); }
namespace bookmenu { void Install(); }
namespace tutorials { void Install(); }
namespace levels { void Install(); }
namespace objedit { void Install(); }
namespace maptab { void Install(); }
namespace protolevels { void Install(); }
namespace dev { void Install(); }
namespace modcheck { void Install(); }
namespace enginemem { void Install(); }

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
    // F1 > Restart the game (overlay::Restart): the old copy is still closing; its single-instance check
    // and the log are free once it is gone (at most 20 s)
    char pid[16] = {};
    if (GetEnvironmentVariableA("PTLEFIX_RESTART_FROM", pid, sizeof(pid)) && pid[0]) {
        SetEnvironmentVariableA("PTLEFIX_RESTART_FROM", nullptr);
        if (HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(std::strtoul(pid, nullptr, 10)))) {
            WaitForSingleObject(old, 20000);
            CloseHandle(old);
        }
    }
    const std::string dir = ExeDir();
    LoadConfig((dir + "ptlefix.ini").c_str());
    if (g_cfg.log) ptlelog::Open((dir + "ptlefix.log").c_str());
    verbose::Open((dir + "ptlefix_verbose.log").c_str());
    LOG("ptlefix %s loaded into %p", PTLEFIX_VERSION, static_cast<void*>(GetModuleHandleA(nullptr)));
    LOG("config: %dx%d window=%d hz=%d msaa=%d af=%d widescreen=%d desktopFriendly=%d", g_cfg.width, g_cfg.height,
        g_cfg.windowMode, g_cfg.refreshRate, g_cfg.msaa, g_cfg.anisotropy, g_cfg.widescreen, g_cfg.desktopFriendly);
    if (!IsSupportedBuild()) {
        LOG("unsupported game build -- no patches applied (dinput8 proxy only)");
        return;
    }
    MakeDpiAware();
    g_gameAttached = true;
    laa::Cleanup(laa::GameExe());  // the copy left by switching Large Address Aware in game
    LOG("large address aware: %s", laa::Active() ? "yes (up to 4 GB)" : "no (2 GB)");
    const int n = reimpl::InstallAll();
    LOG("reimpl: %d functions replaced", n);
    mapedit::DropTemporary("start");  // before the overlay is read
    verbose::HookScriptNatives();
    enginemem::Install();  // before the engine allocates its heap
    resmod::Install();
    branding::Install();  // its title-screen provider runs when the index is built
    testscene::Install();
    mapedit::Install();
    protolevels::Install();
    levelrepair::Install();
    mods::Install();  // before anything opens data files
    movies::Install();
    gfx::Install();
    desktop::Install();
    input::Install();
    enginelog::Install();
    audio::Install();
    dsmix::Install();
    soundsafe::Install();
    mousecam::Install();
    anim::Install();
    jiggle::Install();
    tuning::Install();
    cheats::Install();
    bhop::Install();
    sling::Install();
    framerate::Install();
    shadows::Install();
    water::Install();
    bookmenu::Install();
    tutorials::Install();
    levels::Install();
    objedit::Install();
    maptab::Install();
    dev::Install();
    modcheck::Install();
    cutscenes::Install();
    cinema::Install();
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

// A crash leaves one line in ptlefix.log: the exception, where it happened (module + offset) and
// the stack's first return addresses, so a report from a player says where to look.
LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
void ModuleOf(uintptr_t a, char* out, size_t n) {
    HMODULE m = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(a), &m) && m) {
        char path[MAX_PATH];
        GetModuleFileNameA(m, path, MAX_PATH);
        const char* base = strrchr(path, '\\');
        snprintf(out, n, "%s+%X", base ? base + 1 : path, static_cast<unsigned>(a - reinterpret_cast<uintptr_t>(m)));
    } else {
        snprintf(out, n, "%08X", static_cast<unsigned>(a));
    }
}
LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    static bool once = false;
    if (!once && ep && ep->ExceptionRecord) {
        once = true;
        char where[160];
        ModuleOf(reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress), where, sizeof(where));
        LOG("CRASH: exception %08lX at %s (eip %08lX esp %08lX)", static_cast<unsigned long>(ep->ExceptionRecord->ExceptionCode), where,
            static_cast<unsigned long>(ep->ContextRecord->Eip), static_cast<unsigned long>(ep->ContextRecord->Esp));
        const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(ep->ContextRecord->Esp);
        int shown = 0;
        for (int i = 0; i < 256 && shown < 8 && !IsBadReadPtr(sp + i, 4); ++i) {
            const uintptr_t v = sp[i];
            if (v < 0x401000 || v > 0x7FFF0000) continue;
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery(reinterpret_cast<void*>(v), &mbi, sizeof(mbi)) || !(mbi.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE)))
                continue;
            char m[160];
            ModuleOf(v, m, sizeof(m));
            LOG("CRASH:   stack +%03X %s", i * 4, m);
            ++shown;
        }
        // the call chain by frame pointers (the game's code keeps EBP frames): the real callers,
        // where the scan above also shows stale return addresses
        {
            uintptr_t bp = ep->ContextRecord->Ebp;
            char chain[512] = "";
            size_t len = 0;
            for (int i = 0; i < 12 && bp && !IsBadReadPtr(reinterpret_cast<void*>(bp), 8); ++i) {
                const uintptr_t ret = reinterpret_cast<const uintptr_t*>(bp)[1];
                const uintptr_t next = reinterpret_cast<const uintptr_t*>(bp)[0];
                char m[64];
                ModuleOf(ret, m, sizeof(m));
                len += static_cast<size_t>(snprintf(chain + len, sizeof(chain) - len, "%s%s", i ? " < " : "", m));
                if (len >= sizeof(chain) - 1 || next <= bp) break;
                bp = next;
            }
            LOG("CRASH:   calls: %s", chain);
        }
        diag::Event("CRASH %08lX at %s", static_cast<unsigned long>(ep->ExceptionRecord->ExceptionCode), where);
        diag::Flush();
        levelrepair::OnCrash(ep);  // blame a level instance; a repair run starts the game again
    }
    return g_prevFilter ? g_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

// A fault the game catches itself never reaches CrashFilter, but can leave a lock held (a hang
// later). The first few faults in the game's code or ptlefix's are logged the same way, as
// "FAULT", whether or not something handles them (IsBadReadPtr's probes fault inside Windows and
// are not counted).
LONG WINAPI FaultLogger(EXCEPTION_POINTERS* ep) {
    static volatile LONG n = 0;
    if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != EXCEPTION_PRIV_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW)
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t at = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    const uintptr_t self = reinterpret_cast<uintptr_t>(g_self);
    MEMORY_BASIC_INFORMATION mbi;
    const bool ours = VirtualQuery(reinterpret_cast<void*>(at), &mbi, sizeof(mbi)) && mbi.AllocationBase == reinterpret_cast<void*>(self);
    if (!(at >= 0x401000 && at < 0x880000) && !ours) return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&n) > 8 || code == EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    char where[160];
    ModuleOf(at, where, sizeof(where));
    const ULONG_PTR* info = ep->ExceptionRecord->ExceptionInformation;
    LOG("FAULT: %08lX at %s, thread %lu (%s %08lX); stack:", static_cast<unsigned long>(code), where, GetCurrentThreadId(),
        code == EXCEPTION_ACCESS_VIOLATION ? (info[0] ? "writing" : "reading") : "-", code == EXCEPTION_ACCESS_VIOLATION ? static_cast<unsigned long>(info[1]) : 0ul);
    const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(ep->ContextRecord->Esp);
    int shown = 0;
    for (int i = 0; i < 256 && shown < 8 && !IsBadReadPtr(sp + i, 4); ++i) {
        const uintptr_t v = sp[i];
        if (v < 0x401000 || v > 0x7FFF0000) continue;
        if (!VirtualQuery(reinterpret_cast<void*>(v), &mbi, sizeof(mbi)) || !(mbi.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE)))
            continue;
        char m[160];
        ModuleOf(v, m, sizeof(m));
        LOG("FAULT:   stack +%03X %s", i * 4, m);
        ++shown;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        Init();
        g_prevFilter = SetUnhandledExceptionFilter(CrashFilter);
        AddVectoredExceptionHandler(0, FaultLogger);
    } else if (reason == DLL_PROCESS_DETACH) {
        LOG("process exit%s", reserved ? "" : " (DLL unloaded)");
        if (g_gameAttached) mapedit::DropTemporary("exit");
    }
    return TRUE;
}
