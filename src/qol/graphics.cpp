// Display/graphics QoL: resolution override, MSAA, anisotropic filtering, refresh rate,
// borderless window.
//
// Hooks:
//   - GameMain's call to Settings_Load (0x60D4B9): apply resolution override right after
//     the game reads its settings, before the window and device are created.
//   - Direct3DCreate9 import thunk (0x70F022): wrap IDirect3D9::CreateDevice.
//   - IDirect3DDevice9::Reset / SetSamplerState via vtable.
#include <string>
#include <d3d9.h>
#include <windows.h>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/addresses.h"
#include "../game/types.h"
#include "../game/widescreen_state.h"
#include "../input/bindings.h"
#include "../ui/overlay.h"
#include "graphics.h"
#include "ssao.h"

namespace water { void OnDevice(IDirect3DDevice9* dev); }
namespace wet { void OnDevice(IDirect3DDevice9* dev); }
namespace texpick { void OnDevice(IDirect3DDevice9* dev); void OnDeviceLost(); }
namespace fullbright { void OnDevice(IDirect3DDevice9* dev); }
namespace farlayers { void OnDevice(IDirect3DDevice9* dev); }
namespace d3dtrace { void OnDevice(IDirect3DDevice9* dev); }
namespace hud { void OnDevice(IDirect3DDevice9* dev); }
namespace textures { void OnDevice(IDirect3DDevice9* dev); }
namespace chest { void OnDevice(IDirect3DDevice9* dev); }

namespace plugins { void LoadAll(); }

namespace gfx {
namespace {

// ---------------------------------------------------------------- settings / resolution
using SettingsLoad_t = void(__cdecl*)(const char*);
const auto Settings_Load_Orig = reinterpret_cast<SettingsLoad_t>(addr::Settings_Load);

void DesktopResolution(unsigned& w, unsigned& h) {
    DEVMODEA dm = {};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsA(nullptr, ENUM_CURRENT_SETTINGS, &dm)) {
        w = dm.dmPelsWidth;
        h = dm.dmPelsHeight;
    } else {
        w = static_cast<unsigned>(GetSystemMetrics(SM_CXSCREEN));
        h = static_cast<unsigned>(GetSystemMetrics(SM_CYSCREEN));
    }
}

void Override(uint8_t& field, int value) {
    if (value >= 0) field = value ? 1 : 0;
}

}  // namespace

void ApplyGameOptions(GameSettings& s) {
    Override(s.qualityShadows, g_cfg.shadows);
    Override(s.hiResWater, g_cfg.hiResWater);
    Override(s.fog, g_cfg.fog);
    Override(s.particles, g_cfg.particles);
    Override(s.hqModels, g_cfg.hqModels);
    Override(s.distanceClip, g_cfg.distClip);
    if (g_cfg.distance >= 1 && g_cfg.distance <= 100) {
        s.distance = static_cast<uint32_t>(g_cfg.distance);
        s.distanceUnits = g_cfg.distance * 5 + 95;
    } else if (g_cfg.distance == 0) {
        s.distance = 0;
        s.distanceUnits = 0;
    }
}

namespace {

void __cdecl Settings_Load_Hook(const char* regPath) {
    Settings_Load_Orig(regPath);
    ::plugins::LoadAll();  // first call: game main thread, before the window/device (see plugins.cpp)
    auto& s = GameGlobal<GameSettings>(addr::g_Settings);
    LOG("settings: game chose %ux%u fsaa=%u shadows=%u water=%u fog=%u particles=%u hqmodels=%u clip=%u dist=%u",
        s.width, s.height, s.fsaa, s.qualityShadows, s.hiResWater, s.fog, s.particles, s.hqModels, s.distanceClip,
        s.distance);
    ApplyGameOptions(s);
    bindings::ApplyToGame();

    unsigned w = static_cast<unsigned>(g_cfg.width), h = static_cast<unsigned>(g_cfg.height);
    if (w == 0 || h == 0) DesktopResolution(w, h);
    if (w >= 320 && h >= 240) {
        s.width = w;
        s.height = h;
    }
    if (g_cfg.msaa >= 0) s.fsaa = g_cfg.msaa > 0 ? 1 : 0;
    LOG("settings: using %ux%u", s.width, s.height);
    ws::SetResolution(s.width, s.height);
}

// ---------------------------------------------------------------- D3D9
using Direct3DCreate9_t = IDirect3D9*(WINAPI*)(UINT);
using CreateDevice_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD,
                                                   D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
using Reset_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
using SetSamplerState_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, DWORD, D3DSAMPLERSTATETYPE, DWORD);

CreateDevice_t g_origCreateDevice = nullptr;
Reset_t g_origReset = nullptr;
SetSamplerState_t g_origSetSamplerState = nullptr;
IDirect3D9* g_d3d = nullptr;
UINT g_adapter = 0;
D3DDEVTYPE g_devType = D3DDEVTYPE_HAL;
DWORD g_maxAniso = 0;
DWORD g_capsMaxAniso = 0;
bool g_capsAniso = false;

D3DMULTISAMPLE_TYPE PickMsaa(const D3DPRESENT_PARAMETERS& pp) {
    for (int n = g_cfg.msaa; n >= 2; --n) {
        const auto t = static_cast<D3DMULTISAMPLE_TYPE>(n);
        if (SUCCEEDED(g_d3d->CheckDeviceMultiSampleType(g_adapter, g_devType, pp.BackBufferFormat, pp.Windowed, t, nullptr)) &&
            (!pp.EnableAutoDepthStencil ||
             SUCCEEDED(g_d3d->CheckDeviceMultiSampleType(g_adapter, g_devType, pp.AutoDepthStencilFormat, pp.Windowed, t, nullptr))))
            return t;
    }
    return D3DMULTISAMPLE_NONE;
}

bool FullscreenModeExists(UINT w, UINT h, UINT hz, D3DFORMAT fmt) {
    const UINT n = g_d3d->GetAdapterModeCount(g_adapter, fmt);
    for (UINT i = 0; i < n; ++i) {
        D3DDISPLAYMODE m;
        if (SUCCEEDED(g_d3d->EnumAdapterModes(g_adapter, fmt, i, &m)) && m.Width == w && m.Height == h && m.RefreshRate == hz)
            return true;
    }
    return false;
}

void MakeBorderless(HWND hwnd, UINT w, UINT h) {
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoA(mon, &mi);
    const int mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
    const int x = mi.rcMonitor.left + (mw - static_cast<int>(w)) / 2;
    const int y = mi.rcMonitor.top + (mh - static_cast<int>(h)) / 2;
    SetWindowLongA(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowLongA(hwnd, GWL_EXSTYLE, 0);
    SetWindowPos(hwnd, HWND_TOP, x, y, static_cast<int>(w), static_cast<int>(h), SWP_FRAMECHANGED | SWP_SHOWWINDOW);
}

bool g_msaaDropped = false;
bool g_compositorVsync = false;

using DwmFlush_t = HRESULT(WINAPI*)();
DwmFlush_t DwmFlushFn() {
    static DwmFlush_t f = [] {
        HMODULE m = LoadLibraryA("dwmapi.dll");
        return m ? reinterpret_cast<DwmFlush_t>(GetProcAddress(m, "DwmFlush")) : nullptr;
    }();
    return f;
}

// Does the driver really resolve multisampled depth with RESZ? Native NVIDIA/Intel: not offered.
// Wine's own d3d9 offers it but leaves the texture empty (ssao.cpp checks that too); DXVK does it.
bool ReszWorks() {
    if (!g_d3d) return false;
    D3DDISPLAYMODE mode;
    if (FAILED(g_d3d->GetAdapterDisplayMode(g_adapter, &mode))) return false;
    if (FAILED(g_d3d->CheckDeviceFormat(g_adapter, g_devType, mode.Format, D3DUSAGE_RENDERTARGET, D3DRTYPE_SURFACE,
                                        static_cast<D3DFORMAT>(MAKEFOURCC('R', 'E', 'S', 'Z'))))) return false;
    const bool wine = GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != nullptr;
    if (wine) {
        char path[MAX_PATH] = "";
        GetModuleFileNameA(GetModuleHandleA("d3d9.dll"), path, MAX_PATH);
        CharLowerA(path);
        if (strstr(path, "system32") || strstr(path, "syswow64")) return false;  // Wine's builtin d3d9
    }
    return true;
}

void ApplyPresentOverrides(D3DPRESENT_PARAMETERS& pp, HWND hwnd) {
    if (g_cfg.windowMode == 1) {
        pp.Windowed = TRUE;
        pp.FullScreen_RefreshRateInHz = 0;
        MakeBorderless(hwnd ? hwnd : pp.hDeviceWindow, pp.BackBufferWidth, pp.BackBufferHeight);
    } else if (g_cfg.refreshRate > 0 && !pp.Windowed) {
        if (FullscreenModeExists(pp.BackBufferWidth, pp.BackBufferHeight, static_cast<UINT>(g_cfg.refreshRate), pp.BackBufferFormat))
            pp.FullScreen_RefreshRateInHz = static_cast<UINT>(g_cfg.refreshRate);
    }
    pp.PresentationInterval = g_cfg.vsync ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
    // VSync in a window, native Direct3D 9: the device is multithreaded (the game loads levels on a
    // thread of its own while the render thread draws the loading screen) and the runtime holds the
    // device's lock for the whole of a Present, including the wait for the screen's refresh. The
    // loader's every texture and buffer then waited for that lock (Jungle Valley in 21.7 s, 2.4 s
    // with DXVK, whose Present only queues the frame). A windowed Direct3D 9 Present is a copy for
    // the desktop compositor, which never tears, so the frame is handed over at once and the render
    // thread waits for the compositor (DwmFlush) after the call, holding nothing. DXVK keeps its own
    // VSync (a Vulkan swap chain could tear without it).
    g_compositorVsync = false;
    if (pp.Windowed && g_cfg.vsync && g_cfg.vsyncCompositor && g_cfg.renderer == 0 && DwmFlushFn()) {
        pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        g_compositorVsync = true;
    }
    // (with MSAA and AO both on, ssao copies the depth with a depth-only pass)
    if (g_cfg.msaa >= 0) {
        pp.MultiSampleType = g_cfg.msaa >= 2 ? PickMsaa(pp) : D3DMULTISAMPLE_NONE;
        pp.MultiSampleQuality = 0;
    }
    // AO with MSAA needs the multisampled depth in a readable texture. Without a working RESZ
    // resolve that is a second, depth-only drawing of the whole scene every frame (20-30 fps on a
    // big view), so by default MSAA gives way to SMAA while AO is on ([Graphics] AOWithMSAA=1 keeps it).
    g_msaaDropped = false;
    if (pp.MultiSampleType != D3DMULTISAMPLE_NONE && g_cfg.ao && g_cfg.aoWithMsaa == 0 && !ReszWorks()) {
        LOG("d3d: AO is on and this driver cannot resolve multisampled depth: MSAA off, SMAA instead (AOWithMSAA=1 keeps MSAA)");
        pp.MultiSampleType = D3DMULTISAMPLE_NONE;
        pp.MultiSampleQuality = 0;
        g_msaaDropped = true;
    }
}

HRESULT STDMETHODCALLTYPE SetSamplerState_Hook(IDirect3DDevice9* dev, DWORD s, D3DSAMPLERSTATETYPE t, DWORD v) {
    if (g_maxAniso > 1 && s < 16) {
        if (t == D3DSAMP_MINFILTER && (v == D3DTEXF_LINEAR || v == D3DTEXF_ANISOTROPIC)) {
            g_origSetSamplerState(dev, s, D3DSAMP_MAXANISOTROPY, g_maxAniso);
            v = D3DTEXF_ANISOTROPIC;
        } else if (t == D3DSAMP_MAXANISOTROPY) {
            v = g_maxAniso;
        }
    }
    return g_origSetSamplerState(dev, s, t, v);
}

HRESULT STDMETHODCALLTYPE Reset_Hook(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* pp) {
    D3DPRESENT_PARAMETERS original = *pp;
    ApplyPresentOverrides(*pp, pp->hDeviceWindow);
    overlay::BeforeReset();
    ssao::BeforeReset();
    texpick::OnDeviceLost();
    HRESULT hr = g_origReset(dev, pp);
    if (FAILED(hr)) {
        LOG("d3d: Reset with overrides failed (%08lX), retrying game params", static_cast<unsigned long>(hr));
        *pp = original;
        hr = g_origReset(dev, pp);
    }
    if (SUCCEEDED(hr)) {
        overlay::AfterReset();
        ssao::AfterReset();
    }
    return hr;
}

}  // namespace

void RefreshAnisotropy() {
    const DWORD want = g_cfg.anisotropy > 1 ? static_cast<DWORD>(g_cfg.anisotropy) : 0;
    g_maxAniso = (want && g_capsAniso) ? (want < g_capsMaxAniso ? want : g_capsMaxAniso) : 0;
}

void DebugSetD3D(IDirect3D9* d3d) { g_d3d = d3d; }
bool MsaaDroppedForAo() { return g_msaaDropped; }
bool CompositorVsync() { return g_compositorVsync; }
void WaitCompositor() {
    if (!g_compositorVsync) return;
    if (DwmFlushFn() && SUCCEEDED(DwmFlushFn()())) return;
    static bool told = false;  // no compositor (it can be off on Windows 7): the frame limiter paces alone
    if (!told) LOG("d3d: DwmFlush failed: windowed VSync paced by the frame limit only");
    told = true;
}

std::vector<Mode> DisplayModes() {
    std::vector<Mode> out;
    if (!g_d3d) return out;
    const UINT n = g_d3d->GetAdapterModeCount(g_adapter, D3DFMT_X8R8G8B8);
    for (UINT i = 0; i < n; ++i) {
        D3DDISPLAYMODE m;
        if (FAILED(g_d3d->EnumAdapterModes(g_adapter, D3DFMT_X8R8G8B8, i, &m))) continue;
        if (m.Width < 640 || m.Height < 480) continue;
        out.push_back({m.Width, m.Height, m.RefreshRate});
    }
    return out;
}

namespace {

void HookDevice(IDirect3DDevice9* dev) {
    D3DCAPS9 caps;
    if (SUCCEEDED(dev->GetDeviceCaps(&caps))) {
        g_capsMaxAniso = caps.MaxAnisotropy;
        g_capsAniso = (caps.TextureFilterCaps & D3DPTFILTERCAPS_MINFANISOTROPIC) != 0;
        RefreshAnisotropy();
        LOG("d3d: device caps MaxAnisotropy=%lu -> using %lu", static_cast<unsigned long>(caps.MaxAnisotropy),
            static_cast<unsigned long>(g_maxAniso));
    }
    if (!g_origReset) patch::DeviceHook(dev, 16, reinterpret_cast<void*>(&Reset_Hook), &g_origReset);
    if (!g_origSetSamplerState)
        patch::DeviceHook(dev, 69, reinterpret_cast<void*>(&SetSamplerState_Hook), &g_origSetSamplerState);
}

HRESULT STDMETHODCALLTYPE CreateDevice_Hook(IDirect3D9* self, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags,
                                            D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out) {
    g_adapter = adapter;
    g_devType = type;
    D3DPRESENT_PARAMETERS original = *pp;
    ApplyPresentOverrides(*pp, focus);
    LOG("d3d: CreateDevice %ux%u %s msaa=%d hz=%u flags=%08lX", pp->BackBufferWidth, pp->BackBufferHeight,
        pp->Windowed ? "windowed" : "fullscreen", static_cast<int>(pp->MultiSampleType), pp->FullScreen_RefreshRateInHz,
        static_cast<unsigned long>(flags));
    HRESULT hr = g_origCreateDevice(self, adapter, type, focus, flags, pp, out);
    if (FAILED(hr)) {
        LOG("d3d: CreateDevice with overrides failed (%08lX), retrying game params", static_cast<unsigned long>(hr));
        *pp = original;
        hr = g_origCreateDevice(self, adapter, type, focus, flags, pp, out);
        LOG("d3d: CreateDevice (game params) -> %08lX", static_cast<unsigned long>(hr));
    } else {
        LOG("d3d: CreateDevice ok%s", g_compositorVsync ? " (VSync: the compositor is waited for after each Present)" : "");
    }
    if (SUCCEEDED(hr) && out && *out) {
        HookDevice(*out);
        overlay::OnDeviceCreated(*out, pp->hDeviceWindow ? pp->hDeviceWindow : focus);
        d3dtrace::OnDevice(*out);
        // full bright first (innermost): 0.53 hooked it last, so the game called its DIPUP before hud's,
        // hud saw our code as the caller and stopped recognising the 2D layer: menu text and the book's
        // 2D parts were drawn stretched across the screen again
        fullbright::OnDevice(*out);
        farlayers::OnDevice(*out);
        ssao::OnDevice(*out);  // before hud: hud's DIPUP hook must be the one the game calls
        hud::OnDevice(*out);  // after the trace so its return-address filter sees game code
        textures::OnDevice(*out);
        chest::OnDevice(*out);
        water::OnDevice(*out);
        wet::OnDevice(*out);  // (outermost: Harry's draws get the wet pass after the others' work)
        if (g_cfg.devFeatures) texpick::OnDevice(*out);  // (outermost of all: it needs the game's call sites)
    }
    return hr;
}

// [Display] Renderer=1: Direct3D 9 on Vulkan through DXVK, loaded from dxvk\d3d9.dll next to the exe
// (DXVK, zlib licence; not copied over the system d3d9.dll, so switching back is just the setting).
Direct3DCreate9_t VulkanCreate() {
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    char* slash = strrchr(path, '\\');
    if (!slash) return nullptr;
    // ptlefix's own DXVK settings, in dxvk\ptlefix_dxvk.conf (DXVK_CONFIG_FILE):
    // - DXVK exposes the "RESZ" MSAA depth resolve (what lets ambient occlusion run with MSAA in one
    //   pass, ssao.cpp) only on AMD GPUs; told the GPU is AMD's it does it on any. Nothing in the game
    //   looks at the vendor. [Graphics] DxvkResolveZ=0 leaves DXVK as it is.
    // - DXVK 3.1's descriptor-heap binding model (VK_EXT_descriptor_heap, newer NVIDIA drivers) gave
    //   the hi-res water's pixel shader the wave normals (a vertex texture) where its texture layer
    //   is: the water came out solid blue (0.47 report, RTX 3060, driver 610). Off unless
    //   [Graphics] DxvkDescriptorHeap=1.
    {
        std::string text = "# written by ptlefix at every start ([Graphics] DxvkResolveZ, DxvkDescriptorHeap)\r\n";
        const bool resz = g_cfg.dxvkResolveZ && g_cfg.ao && g_cfg.msaa != 0;
        if (resz) text += "d3d9.customVendorId = 1002\r\n";
        if (!g_cfg.dxvkDescriptorHeap) text += "dxvk.enableDescriptorHeap = False\r\n";
        char conf[MAX_PATH];
        lstrcpynA(conf, path, MAX_PATH);
        strcpy(strrchr(conf, '\\') + 1, "dxvk\\ptlefix_dxvk.conf");
        HANDLE f = CreateFileA(conf, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &w, nullptr);
            CloseHandle(f);
            SetEnvironmentVariableA("DXVK_CONFIG_FILE", conf);
            LOG("d3d: DXVK settings (%s):%s%s", conf, resz ? " told the GPU is AMD's (the MSAA depth resolve AO uses);" : "",
                g_cfg.dxvkDescriptorHeap ? " descriptor heap DXVK's choice" : " descriptor heap off");
        }
    }
    strcpy(slash + 1, "dxvk\\d3d9.dll");
    HMODULE m = LoadLibraryA(path);
    if (!m) {
        LOG("d3d: Vulkan renderer selected but %s could not be loaded (error %lu), using Direct3D 9", path,
            static_cast<unsigned long>(GetLastError()));
        return nullptr;
    }
    auto fn = reinterpret_cast<Direct3DCreate9_t>(GetProcAddress(m, "Direct3DCreate9"));
    LOG("d3d: Vulkan renderer: %s %s", path, fn ? "loaded" : "has no Direct3DCreate9");
    return fn;
}

IDirect3D9* WINAPI Direct3DCreate9_Hook(UINT sdk) {
    Direct3DCreate9_t real = *reinterpret_cast<Direct3DCreate9_t*>(addr::iat_Direct3DCreate9);
    if (g_cfg.renderer == 1)
        if (Direct3DCreate9_t vk = VulkanCreate()) real = vk;
    IDirect3D9* d3d = real(sdk);
    if (d3d && real != *reinterpret_cast<Direct3DCreate9_t*>(addr::iat_Direct3DCreate9) && d3d->GetAdapterCount() == 0) {
        LOG("d3d: DXVK found no Vulkan GPU it can use (it needs Vulkan 1.3)");
        d3d->Release();
        d3d = nullptr;
    }
    if (!d3d && real != *reinterpret_cast<Direct3DCreate9_t*>(addr::iat_Direct3DCreate9)) {
        LOG("d3d: DXVK could not start (no Vulkan driver?), falling back to Direct3D 9");
        real = *reinterpret_cast<Direct3DCreate9_t*>(addr::iat_Direct3DCreate9);
        d3d = real(sdk);
    }
    LOG("d3d: Direct3DCreate9(%u) -> %p", sdk, static_cast<void*>(d3d));
    if (d3d) {
        g_d3d = d3d;
        void* prev = patch::VtableSwap(d3d, 16, reinterpret_cast<void*>(&CreateDevice_Hook));
        if (!g_origCreateDevice && prev != reinterpret_cast<void*>(&CreateDevice_Hook))
            g_origCreateDevice = reinterpret_cast<CreateDevice_t>(prev);
    }
    return d3d;
}

}  // namespace

void Install() {
    // Settings_Load runs twice: in GameMain (window size) and again in Input_Init, which
    // zeroes the struct and reloads it right before the D3D device is created.
    int n = 0;
    n += patch::RedirectCall(addr::site_GameMain_SettingsLoad, reinterpret_cast<void*>(&Settings_Load_Hook));
    n += patch::RedirectCall(addr::site_InputInit_SettingsLoad, reinterpret_cast<void*>(&Settings_Load_Hook));
    LOG("gfx: settings hook installed at %d/2 call sites", n);
    if (patch::MatchesHex(addr::Direct3DCreate9_thunk, "FF 25 BC 92 86 00") &&
        patch::Jmp(addr::Direct3DCreate9_thunk, reinterpret_cast<void*>(&Direct3DCreate9_Hook), 6))
        LOG("gfx: Direct3DCreate9 hook installed");
    else
        LOG("gfx: Direct3DCreate9 thunk not recognised, D3D features off");
}

}  // namespace gfx
