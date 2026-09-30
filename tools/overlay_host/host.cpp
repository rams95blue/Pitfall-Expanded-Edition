// Overlay test host: renders the ptlefix menu without the game, for screenshots / UI work.
//   overlay_host.exe [tab] [frames]      (dinput8.dll = ptlefix must sit next to it)
#include <d3d9.h>
#include <windows.h>
#include <cstdio>
#include <cstdlib>

static void SaveBmp(IDirect3DDevice9* dev, const char* path) {
    IDirect3DSurface9 *bb = nullptr, *sys = nullptr;
    D3DSURFACE_DESC d;
    dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    bb->GetDesc(&d);
    dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr);
    if (FAILED(dev->GetRenderTargetData(bb, sys))) { printf("GetRenderTargetData failed\n"); return; }
    D3DLOCKED_RECT lr;
    sys->LockRect(&lr, nullptr, D3DLOCK_READONLY);
    FILE* f = fopen(path, "wb");
    BITMAPFILEHEADER fh = {};
    BITMAPINFOHEADER ih = {};
    ih.biSize = sizeof(ih); ih.biWidth = (LONG)d.Width; ih.biHeight = -(LONG)d.Height; ih.biPlanes = 1; ih.biBitCount = 32;
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + d.Width * d.Height * 4;
    fwrite(&fh, sizeof(fh), 1, f); fwrite(&ih, sizeof(ih), 1, f);
    for (UINT y = 0; y < d.Height; ++y) fwrite((char*)lr.pBits + y * lr.Pitch, 4, d.Width, f);
    fclose(f);
    sys->UnlockRect(); sys->Release(); bb->Release();
    printf("saved %s\n", path);
}

static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

int main(int argc, char** argv) {
    const int tab = argc > 1 ? atoi(argv[1]) : 0;
    const int frames = argc > 2 ? atoi(argv[2]) : 600;
    WNDCLASSA wc = {};
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "ptlehost";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("ptlehost", "ptlefix overlay host", WS_POPUP | WS_VISIBLE, 0, 0, 1600, 900, nullptr, nullptr, wc.hInstance, nullptr);
    IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_COPY;  // back buffer survives Present -> screenshot
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = 1600;
    pp.BackBufferHeight = 900;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    IDirect3DDevice9* dev = nullptr;
    if (FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev))) {
        printf("CreateDevice failed\n");
        return 1;
    }
    HMODULE fix = LoadLibraryA("dinput8.dll");
    auto attach = reinterpret_cast<void(__cdecl*)(IDirect3DDevice9*, HWND, IDirect3D9*, int)>(GetProcAddress(fix, "PtlefixDebugAttach"));
    if (!attach) { printf("no PtlefixDebugAttach in dinput8.dll\n"); return 1; }
    attach(dev, hwnd, d3d, tab);
    for (int f = 0; f < frames; ++f) {
        MSG msg;
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        // fake "game" frame: jungle-ish gradient stripes
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, D3DCOLOR_XRGB(20, 60 + (f % 60), 30), 1.0f, 0);
        dev->BeginScene();
        dev->EndScene();
        dev->Present(nullptr, nullptr, nullptr, nullptr);
        if (f == frames - 1) { char p[64]; sprintf(p, "shot_tab%d.bmp", tab); SaveBmp(dev, p); }
        Sleep(16);
    }
    return 0;
}
