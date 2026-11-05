// Diagnostic trace ([Debug] Trace=1, or F1 > System): a running record of what the game and the mod
// are doing while someone plays, written to ptlefix_trace.log next to the game. Made for bug
// reports and for learning how the engine behaves: send the file along with ptlefix.log.
//
// Recorded:
//   - start: Windows version, the d3d9.dll in use (native or DXVK), adapter, device settings, caps
//   - every second ("S"): frame rate and frame-time spread, draw calls per frame, map, Harry's state,
//     position and speed, camera field of view, cutscene / menu flags, what the AO and
//     post-processing passes did, memory in use (the game is a 32-bit program)
//   - events as they happen ("E"): Harry's state changes (with how long the last one lasted),
//     controller buttons, map loads and how long they took, cutscenes starting and ending, the
//     menu opening, long frames (hitches), the device's vtable changing, our hooks being lost
//   - the device hooks ("H"): every Direct3D slot the mod hooks and which module owns it now
//
// Everything is read on the game thread at Present, so it costs nothing measurable with the trace
// off and very little with it on (one formatted line per second plus the events).
#include <d3d9.h>
#include <psapi.h>
#include <windows.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../input/input.h"
#include "diag.h"

namespace mousecam { double SinceFollow(); }
namespace levels { bool InLevel(); }
namespace overlay { bool IsOpen(); }
namespace ssao {
const char* Status();
void Stats(diag::RenderStats& out);
}
namespace postfx { const char* Summary(); }

namespace diag {
namespace {

FILE* g_f = nullptr;
bool g_on = false;
CRITICAL_SECTION g_cs;
volatile LONG g_draws = 0;  // draw calls since the last Present

double Now() {
    static LARGE_INTEGER f = {};
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

double g_t0 = 0;

void Line(char kind, const char* fmt, va_list ap) {
    if (!g_f) return;
    EnterCriticalSection(&g_cs);
    std::fprintf(g_f, "%9.3f %c ", Now() - g_t0, kind);
    std::vfprintf(g_f, fmt, ap);
    std::fputc('\n', g_f);
    LeaveCriticalSection(&g_cs);
}

void L(char kind, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    Line(kind, fmt, ap);
    va_end(ap);
}

std::string ModuleOf(const void* p) {
    HMODULE m = nullptr;
    char name[MAX_PATH] = "?";
    if (p && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                static_cast<LPCSTR>(p), &m) && m)
        GetModuleFileNameA(m, name, sizeof(name));
    const char* b = std::strrchr(name, '\\');
    return b ? b + 1 : name;
}

std::string FullModulePath(const char* mod) {
    char path[MAX_PATH] = "?";
    HMODULE m = GetModuleHandleA(mod);
    if (m) GetModuleFileNameA(m, path, sizeof(path));
    return path;
}

std::string FileVersion(const std::string& path) {
    DWORD h = 0;
    const DWORD n = GetFileVersionInfoSizeA(path.c_str(), &h);
    if (!n) return "?";
    std::string buf(n, '\0');
    if (!GetFileVersionInfoA(path.c_str(), 0, n, &buf[0])) return "?";
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (!VerQueryValueA(buf.data(), "\\", reinterpret_cast<void**>(&fi), &len) || !fi) return "?";
    char v[64];
    std::snprintf(v, sizeof(v), "%u.%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS), HIWORD(fi->dwFileVersionLS),
                  LOWORD(fi->dwFileVersionLS));
    return v;
}

template <class T>
bool Rd(uintptr_t a, T& out) {
    if (a < 0x10000 || IsBadReadPtr(reinterpret_cast<const void*>(a), sizeof(T))) return false;
    std::memcpy(&out, reinterpret_cast<const void*>(a), sizeof(T));
    return true;
}

const char* StateName(int st) {
    static char buf[32];
    uintptr_t nm = 0;
    if (st < 0 || st > 400 || !Rd(0x8EAB38 + static_cast<uintptr_t>(st) * 0x30 + 4, nm) || IsBadReadPtr(reinterpret_cast<void*>(nm), 1))
        return "?";
    lstrcpynA(buf, reinterpret_cast<const char*>(nm), sizeof(buf));
    return buf;
}

std::string MapName() {
    uintptr_t mgr = 0, lvl = 0, nm = 0;
    if (!Rd(0x91F858, mgr) || !Rd(mgr + 0x1C, lvl) || !Rd(lvl + 4, nm) || IsBadReadPtr(reinterpret_cast<void*>(nm), 1)) return "";
    char b[32] = {};
    lstrcpynA(b, reinterpret_cast<const char*>(nm), sizeof(b));
    return b;
}

bool HarryPos(uintptr_t h, float* out) {
    uintptr_t vt = 0, fn = 0;
    if (!Rd(h, vt) || !Rd(vt + 0x88, fn) || fn < 0x401000 || fn > 0x800000) return false;
    float v[4] = {};
    using F = void(__thiscall*)(void*, float*);
    reinterpret_cast<F>(fn)(reinterpret_cast<void*>(h), v);
    if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) return false;
    std::memcpy(out, v, 12);
    return true;
}

// ---- per-second accumulation
struct Second {
    int frames = 0;
    double ftSum = 0, ftMax = 0, ftMin = 1e9;
    long draws = 0, drawsMax = 0;
    int hitches = 0;
} g_s;

double g_lastFrame = 0, g_lastSecond = 0;
int g_lastState = -999;
double g_stateSince = 0;
uint32_t g_lastButtons = 0;
std::string g_lastMap;
bool g_lastInLevel = false;
double g_loadStart = 0;
bool g_lastCutscene = false, g_lastMenu = false;
void* g_lastVt = nullptr;
uint32_t g_lastHeroics = 0;
uint32_t g_lastAnim = 0;

void DumpHooks(IDirect3DDevice9* dev, const char* why) {
    patch::HookInfo hi[64];
    const int n = patch::DeviceHooks(dev, hi, 64);
    void** vt = dev ? *reinterpret_cast<void***>(dev) : nullptr;
    L('H', "device %p vtable %p (%s), %d hooks (%s)", static_cast<void*>(dev), static_cast<void*>(vt), ModuleOf(vt).c_str(), n, why);
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&DumpHooks), &self);
    for (int i = 0; i < n; ++i) {
        HMODULE m = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(hi[i].current), &m);
        L('H', "  slot %3u ours %p, table has %p (%s)%s", static_cast<unsigned>(hi[i].slot), hi[i].ours, hi[i].current,
          ModuleOf(hi[i].current).c_str(), m == self ? "" : "  <- NOT the mod: hook lost or another program in front");
    }
}

void Header(IDirect3DDevice9* dev) {
    using RtlGetVersion_t = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW rv = {};
    rv.dwOSVersionInfoSize = sizeof(rv);
    if (auto f = reinterpret_cast<RtlGetVersion_t>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion"))) f(&rv);
    const bool wine = GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != nullptr;
    L('I', "Windows %lu.%lu build %lu%s", rv.dwMajorVersion, rv.dwMinorVersion, rv.dwBuildNumber, wine ? " (Wine)" : "");
    const std::string d3d = FullModulePath("d3d9.dll");
    L('I', "d3d9.dll: %s version %s%s", d3d.c_str(), FileVersion(d3d).c_str(),
      GetModuleHandleA("dxgi.dll") || std::strstr(d3d.c_str(), "dxvk") ? " (DXVK?)" : "");
    if (!dev) return;
    IDirect3D9* d3 = nullptr;
    D3DDEVICE_CREATION_PARAMETERS cp = {};
    if (SUCCEEDED(dev->GetDirect3D(&d3)) && SUCCEEDED(dev->GetCreationParameters(&cp))) {
        D3DADAPTER_IDENTIFIER9 id = {};
        if (SUCCEEDED(d3->GetAdapterIdentifier(cp.AdapterOrdinal, 0, &id)))
            L('I', "adapter: %s (driver %s %u.%u.%u.%u, vendor %04lX device %04lX)", id.Description, id.Driver,
              HIWORD(id.DriverVersion.HighPart), LOWORD(id.DriverVersion.HighPart), HIWORD(id.DriverVersion.LowPart),
              LOWORD(id.DriverVersion.LowPart), id.VendorId, id.DeviceId);
        L('I', "device: flags %08lX type %d", cp.BehaviorFlags, static_cast<int>(cp.DeviceType));
    }
    if (d3) d3->Release();
    D3DCAPS9 caps = {};
    if (SUCCEEDED(dev->GetDeviceCaps(&caps)))
        L('I', "caps: VS %lu.%lu PS %lu.%lu, max texture %lux%lu, max anisotropy %lu, RTs %lu", (caps.VertexShaderVersion >> 8) & 0xFF,
          caps.VertexShaderVersion & 0xFF, (caps.PixelShaderVersion >> 8) & 0xFF, caps.PixelShaderVersion & 0xFF, caps.MaxTextureWidth,
          caps.MaxTextureHeight, caps.MaxAnisotropy, caps.NumSimultaneousRTs);
    IDirect3DSwapChain9* sc = nullptr;
    D3DPRESENT_PARAMETERS pp = {};
    if (SUCCEEDED(dev->GetSwapChain(0, &sc)) && sc) {
        sc->GetPresentParameters(&pp);
        sc->Release();
        L('I', "swap chain: %ux%u fmt %d, %s, msaa %d q%lu, refresh %u, interval %08X, depth fmt %d", pp.BackBufferWidth, pp.BackBufferHeight,
          static_cast<int>(pp.BackBufferFormat), pp.Windowed ? "windowed" : "fullscreen", static_cast<int>(pp.MultiSampleType),
          pp.MultiSampleQuality, pp.FullScreen_RefreshRateInHz, pp.PresentationInterval, static_cast<int>(pp.AutoDepthStencilFormat));
    }
    L('I', "settings: ao %d (quality %d, depth copy %d) bloom %d grading %d shafts %d sharpen %d dof %d fxaa %d fov+ %.1f fps %d",
      g_cfg.ao, g_cfg.aoQuality, g_cfg.aoDepthCopy, g_cfg.bloom, g_cfg.colorGrading, g_cfg.sunShafts, g_cfg.sharpen, g_cfg.dof, g_cfg.fxaa,
      g_cfg.fovExtra, g_cfg.fpsLimit);
    DumpHooks(dev, "start");
}

}  // namespace

bool On() { return g_on; }

void Event(const char* fmt, ...) {
    if (!g_on) return;
    va_list ap;
    va_start(ap, fmt);
    Line('E', fmt, ap);
    va_end(ap);
}

void CountDraw() { InterlockedIncrement(&g_draws); }
double g_presentWait = 0, g_presentWaitMax = 0;  // this second (game thread)
void NotePresentWait(double s) {
    g_presentWait += s;
    if (s > g_presentWaitMax) g_presentWaitMax = s;
}

void Start() {
    if (g_on) return;
    InitializeCriticalSection(&g_cs);
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    char* s = std::strrchr(path, '\\');
    if (s) s[1] = 0;
    lstrcatA(path, "ptlefix_trace.log");
    g_f = std::fopen(path, "w");
    if (!g_f) return;
    std::setvbuf(g_f, nullptr, _IOFBF, 1 << 16);
    g_t0 = Now();
    g_on = true;
    L('I', "ptlefix diagnostic trace. Columns: seconds since start, kind (I info, H hooks, S each second, E event)");
    L('I', "S line: fps, frame ms avg/min/max, draws per frame avg/max, map, Harry state name(id) pos speed, fov, flags, ao/post");
    LOG("diag: trace on (ptlefix_trace.log)");
}

void Stop() {
    if (!g_on) return;
    L('I', "trace stopped");
    g_on = false;
    EnterCriticalSection(&g_cs);
    std::fclose(g_f);
    g_f = nullptr;
    LeaveCriticalSection(&g_cs);
}

void Flush() {
    if (!g_f) return;
    EnterCriticalSection(&g_cs);
    std::fflush(g_f);
    LeaveCriticalSection(&g_cs);
}

void Install() {
    if (g_cfg.debugTrace) Start();
}

// game thread, at the top of Present
void OnPresent(IDirect3DDevice9* dev) {
    if (!g_on) return;
    static bool header = false;
    if (!header) {
        header = true;
        Header(dev);
    }
    const double now = Now();
    const long draws = InterlockedExchange(&g_draws, 0);
    if (g_lastFrame > 0) {
        const double ft = now - g_lastFrame;
        ++g_s.frames;
        g_s.ftSum += ft;
        if (ft > g_s.ftMax) g_s.ftMax = ft;
        if (ft < g_s.ftMin) g_s.ftMin = ft;
        g_s.draws += draws;
        if (draws > g_s.drawsMax) g_s.drawsMax = draws;
        if (ft > 0.1 && levels::InLevel()) {
            ++g_s.hitches;
            if (g_s.hitches <= 3) L('E', "long frame %.0f ms (%ld draws)", ft * 1000, draws);
        }
    }
    g_lastFrame = now;

    // device vtable changes / hooks lost
    if (dev) {
        void* vt = *reinterpret_cast<void**>(dev);
        if (vt != g_lastVt) {
            if (g_lastVt) DumpHooks(dev, "the device's vtable changed");
            g_lastVt = vt;
        }
        // and once a few seconds in: native d3d9 rewrites table entries shortly after creation,
        // this shows whether the repair put every hook back
        static double first = 0;
        static bool again = false;
        if (!first) first = now;
        if (!again && now - first > 8.0) {
            again = true;
            DumpHooks(dev, "8 s in");
        }
    }

    // map loads
    const bool inLevel = levels::InLevel();
    if (inLevel != g_lastInLevel) {
        if (!inLevel) {
            g_loadStart = now;
            L('E', "left map %s (loading)", g_lastMap.c_str());
        } else {
            const std::string m = MapName();
            L('E', "in map %s%s (load took %.1f s)", m.c_str(), m == g_lastMap ? " again" : "", g_loadStart > 0 ? now - g_loadStart : 0.0);
            g_lastMap = m;
        }
        g_lastInLevel = inLevel;
    }

    const bool cut = mousecam::SinceFollow() > 0.4;
    if (cut != g_lastCutscene) {
        L('E', cut ? "scripted camera (path camera or cutscene) takes over" : "follow camera back");
        g_lastCutscene = cut;
    }
    const bool menu = overlay::IsOpen();
    if (menu != g_lastMenu) {
        L('E', menu ? "F1 menu opened" : "F1 menu closed");
        g_lastMenu = menu;
    }

    // Harry
    uintptr_t h = 0;
    int16_t st = -1;
    float pos[3] = {}, speed = 0;
    // (right after a load Harry's object can still be uninitialised: state 0xCDCD, position -4e8)
    bool hok = inLevel && Rd(0x917034, h) && Rd(h + 0x3DC, st) && st >= 0 && st < 200;
    if (hok) {
        Rd(h + 0x344, speed);
        HarryPos(h, pos);
        if (st != g_lastState) {
            float vx = 0, vy = 0;
            Rd(h + 0x330, vx), Rd(h + 0x334, vy);
            char from[32];
            lstrcpynA(from, g_lastState >= 0 ? StateName(g_lastState) : "-", sizeof(from));
            L('E', "harry %s(%d) -> %s(%d) after %.2f s, v %.1f (%.1f %.1f) at %.1f %.1f %.1f", from,
              g_lastState, StateName(st), st, g_stateSince > 0 ? now - g_stateSince : 0.0, speed, vx, vy, pos[0], pos[1], pos[2]);
            g_lastState = st;
            g_stateSince = now;
        }
        // heroic items owned (+0x1904.. pairs of owned flag / hash)
        uint32_t mask = 0;
        for (int i = 0; i < 6; ++i) {
            uint32_t o = 0;
            if (Rd(h + 0x1904 + i * 8, o) && (o & 0xFF)) mask |= 1u << i;
        }
        if (mask != g_lastHeroics) {
            L('E', "harry upgrades/items mask %03X (was %03X)", mask, g_lastHeroics);
            g_lastHeroics = mask;
        }
        // first animation channel's animation (hash)
        uintptr_t root = 0, node = 0, ch = 0, res = 0;
        uint32_t anim = 0;
        if (Rd(h + 0xB4 + 0x2C + 8, root) && root && Rd(root + 0x1C, ch) && Rd(ch + 0x78, res) && Rd(res + 0xC, anim) && anim != g_lastAnim) {
            (void)node;
            L('E', "harry animation %08X", anim);
            g_lastAnim = anim;
        }
    }
    const uint32_t b = input::GetMonitor().buttons;
    if (b != g_lastButtons) {
        const auto& m = input::GetMonitor();
        L('E', "buttons %08X (stick %.2f %.2f, right %.2f %.2f)", b, m.lx, m.ly, m.rx, m.ry);
        g_lastButtons = b;
    }

    if (now - g_lastSecond >= 1.0) {
        RenderStats rs = {};
        ssao::Stats(rs);
        const float fov = rs.projY > 0 ? 2.0f * std::atan(1.0f / rs.projY) * 57.29578f : 0.0f;
        const float hfov = rs.projX > 0 ? 2.0f * std::atan(1.0f / rs.projX) * 57.29578f : 0.0f;
        PROCESS_MEMORY_COUNTERS_EX pm = {};
        pm.cb = sizeof(pm);
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof(pm));
        MEMORYSTATUSEX ms = {};
        ms.dwLength = sizeof(ms);
        GlobalMemoryStatusEx(&ms);
        const double usedVa = static_cast<double>(ms.ullTotalVirtual - ms.ullAvailVirtual) / 1048576.0;
        const int fr = g_s.frames ? g_s.frames : 1;
        L('S', "%d fps, ms %.1f/%.1f/%.1f (in Present %.1f/%.1f: GPU or VSync), draws %ld/%ld, map %s, %s(%d) pos %.1f %.1f %.1f v %.1f, fov %.0fx%.0f, %s%s%s, ao %s runs %d "
               "copy-draws %ld, post %s, reflections %d passes %ld draws (%ld skipped%s), mem %.0f MB (va %.0f MB)",
          g_s.frames, g_s.ftSum / fr * 1000, (g_s.ftMin < 1e8 ? g_s.ftMin : 0) * 1000, g_s.ftMax * 1000, g_presentWait / fr * 1000,
          g_presentWaitMax * 1000, g_s.draws / fr, g_s.drawsMax,
          inLevel ? MapName().c_str() : "-", hok ? StateName(st) : "-", st, pos[0], pos[1], pos[2], speed, hfov, fov,
          cut ? "scripted-cam " : "", menu ? "menu " : "", inLevel ? "level" : "loading/front end", ssao::Status(), rs.runs, rs.mirrorDraws,
          postfx::Summary(), rs.reflPasses, rs.reflDraws, rs.reflSkipped, rs.reflHalf ? ", every other frame" : "",
          static_cast<double>(pm.PrivateUsage) / 1048576.0, usedVa);
        g_s = Second();
        g_presentWait = g_presentWaitMax = 0;
        g_lastSecond = now;
        Flush();
    }
}

}  // namespace diag
