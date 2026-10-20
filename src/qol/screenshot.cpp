// Screenshots and hiding the HUD.
//
// [Controls] ScreenshotKey (default F12): the frame as the game drew it (before the mod's menu,
// FPS counter and notes) is saved as a PNG in Game\screenshots\ (PTLE_<date>_<time>.png). The back
// buffer is copied on the render thread; the PNG is written by Windows' own encoder (WIC) on a
// worker thread so the game doesn't hitch.
// [Controls] HideHudKey (default F10): hides the HUD (the HUD window's hearts, bars and items, and the
// 2D layer: counters, prompts, hint boxes) for clean pictures; menus still show. hud.cpp asks Hidden().
#include <d3d9.h>
#include <wincodec.h>
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../core/config.h"
#include "../core/log.h"
#include "../input/keys.h"

namespace overlay { bool IsOpen(); void ShowNote(const char* text); }

namespace screenshot {
namespace {

bool g_hidden = false;
bool g_shotPrev = false, g_hidePrev = false;

struct Job {
    std::string path;
    UINT w, h;
    std::vector<uint8_t> px;  // BGRX rows, tightly packed
};

DWORD WINAPI Encode(void* p) {
    Job* j = static_cast<Job*>(p);
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* f = nullptr;
    IWICStream* s = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                                         reinterpret_cast<void**>(&f)));
    std::wstring wpath(j->path.begin(), j->path.end());
    ok = ok && SUCCEEDED(f->CreateStream(&s)) && SUCCEEDED(s->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE));
    ok = ok && SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(s, WICBitmapEncoderNoCache));
    ok = ok && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) && SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(j->w, j->h));
    // Windows' PNG encoder has no 32bpp-without-alpha format (Wine's does): it answers 24bppBGR or
    // 32bppBGRA instead, so the pixels are repacked for whichever it chose.
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    ok = ok && SUCCEEDED(fr->SetPixelFormat(&fmt));
    UINT stride = 0;
    if (ok && fmt == GUID_WICPixelFormat24bppBGR) {
        stride = (j->w * 3 + 3) & ~3u;
        std::vector<uint8_t> out(static_cast<size_t>(stride) * j->h);
        for (UINT y = 0; y < j->h; ++y) {
            const uint8_t* s4 = &j->px[static_cast<size_t>(y) * j->w * 4];
            uint8_t* d3 = &out[static_cast<size_t>(y) * stride];
            for (UINT x = 0; x < j->w; ++x) { d3[x * 3] = s4[x * 4]; d3[x * 3 + 1] = s4[x * 4 + 1]; d3[x * 3 + 2] = s4[x * 4 + 2]; }
        }
        j->px.swap(out);
    } else if (ok && (fmt == GUID_WICPixelFormat32bppBGRA || fmt == GUID_WICPixelFormat32bppBGR)) {
        stride = j->w * 4;
        for (size_t i = 3; i < j->px.size(); i += 4) j->px[i] = 0xFF;
    } else if (ok) {
        LOG("screenshot: the PNG encoder offered an unexpected pixel format");
        ok = false;
    }
    ok = ok && SUCCEEDED(fr->WritePixels(j->h, stride, static_cast<UINT>(j->px.size()), j->px.data()));
    ok = ok && SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    if (fr) fr->Release();
    if (enc) enc->Release();
    if (s) s->Release();
    if (f) f->Release();
    if (SUCCEEDED(co)) CoUninitialize();
    if (!ok) DeleteFileW(wpath.c_str());  // no empty files left behind
    LOG("screenshot: %s %s", j->path.c_str(), ok ? "saved" : "could not be written");
    delete j;
    return 0;
}

std::string Folder() {
    std::string d = ConfigPath();
    d = d.substr(0, d.find_last_of("\\/") + 1) + "screenshots\\";
    CreateDirectoryA(d.c_str(), nullptr);
    return d;
}

void Take(IDirect3DDevice9* dev) {
    IDirect3DSurface9 *bb = nullptr, *rt = nullptr, *sys = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    D3DSURFACE_DESC d;
    bb->GetDesc(&d);
    Job* j = nullptr;
    if ((d.Format == D3DFMT_X8R8G8B8 || d.Format == D3DFMT_A8R8G8B8) &&
        SUCCEEDED(dev->CreateRenderTarget(d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr)) &&
        SUCCEEDED(dev->StretchRect(bb, nullptr, rt, nullptr, D3DTEXF_NONE)) &&
        SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
        SUCCEEDED(dev->GetRenderTargetData(rt, sys))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            j = new Job();
            j->w = d.Width;
            j->h = d.Height;
            j->px.resize(static_cast<size_t>(d.Width) * d.Height * 4);
            for (UINT y = 0; y < d.Height; ++y)
                std::memcpy(&j->px[static_cast<size_t>(y) * d.Width * 4], static_cast<const uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch,
                            static_cast<size_t>(d.Width) * 4);
            sys->UnlockRect();
        }
    }
    if (sys) sys->Release();
    if (rt) rt->Release();
    bb->Release();
    if (!j) {
        LOG("screenshot: back buffer not readable (format %d)", static_cast<int>(d.Format));
        return;
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    char name[64];
    std::snprintf(name, sizeof(name), "PTLE_%04u-%02u-%02u_%02u-%02u-%02u_%03u.png", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
                  t.wMilliseconds);
    j->path = Folder() + name;
    HANDLE th = CreateThread(nullptr, 0, Encode, j, 0, nullptr);
    if (th) CloseHandle(th);
    else delete j;
    char note[96];
    std::snprintf(note, sizeof(note), "Screenshot saved (screenshots\\%s)", name);
    overlay::ShowNote(note);
}

bool Focused() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}
bool KeyDown(uint8_t dik) {
    const int vk = keys::ToVk(dik);
    return vk > 0 && Focused() && (GetAsyncKeyState(vk) & 0x8000);
}

}  // namespace

bool Hidden() { return g_hidden; }

// render thread, at Present before the mod draws anything of its own
void OnPresent(IDirect3DDevice9* dev) {
    const bool shot = KeyDown(g_cfg.screenshotKey);
    if (shot && !g_shotPrev && dev) Take(dev);
    g_shotPrev = shot;
    const bool hide = !overlay::IsOpen() && KeyDown(g_cfg.hideHudKey);
    if (hide && !g_hidePrev) {
        g_hidden = !g_hidden;
        LOG("screenshot: HUD %s", g_hidden ? "hidden" : "shown");
        overlay::ShowNote(g_hidden ? "HUD hidden" : "HUD shown");
    }
    g_hidePrev = hide;
}

}  // namespace screenshot
