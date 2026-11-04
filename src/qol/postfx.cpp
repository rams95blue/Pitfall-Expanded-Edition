// Post-processing of the 3D view: SMAA / FXAA, bloom, sun shafts, colour grading, sharpening and
// depth of field in cutscenes. Runs from ssao::Run, i.e. right after the world is drawn and before
// the HUD / menus, so those stay untouched.
//
// Chain (quarter / eighth resolution targets are full-screen proportional, so every pass addresses
// them with the same screen uv as the full-resolution textures):
//   back buffer (3D window) --StretchRect--> scene copy
//   [SMAA: edges -> weights -> blend | FXAA] -> scene' (or straight to the back buffer if nothing else)
//   bloom:  bright pass 1/4 -> blur H/V -> 1/8 -> blur H/V
//   shafts: sky mask 1/4 (depth at its cleared value, near the sun) -> radial blur, coarse then fine
//   DOF:    1/4 copy -> blur H/V (only in cutscenes)
//   final:  sharpen, DOF, + bloom, + shafts, grade, vignette -> back buffer
//
// The sun: most maps light characters from straight above (their EIDirLight points up, c5 of the
// model shaders), and no level object knows where the painted sun is in the sky, so its direction
// is a per-map parameter (F1 > Post FX has "point the sun where the camera looks").
//
// The map: GetCurLevel (script native 2:34, 0x6BC7C0) reads *(0x91F858) + 0x1C, the current level
// object; its +4 is the level's name ("a03" ...).
#include "graphics.h"
#include "postfx.h"

#include <d3d9.h>
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../third_party/imgui/imgui.h"
#include "../../third_party/smaa/AreaTex.h"
#include "../../third_party/smaa/SearchTex.h"
#include "../core/config.h"
#include "../core/log.h"
#include "post_shaders_bin.h"
#include "ssao_shaders_bin.h"

namespace mousecam { double SinceFollow(); }
namespace levels {
void Request(const char* name);
void TestMap();
extern const char* const kKnown[];
extern const char* const kTitle[];
extern const int kKnownCount;
}  // namespace levels
namespace menu { float Scale(); void Help(const char*); }
namespace water { bool CameraUnderwater(const float* cam); }
namespace headlook { bool CameraInMud(const float* cam); }
namespace ssao { bool MainCamera(float* pos, float* fwd); }

namespace postfx {
namespace {

IDirect3DDevice9* g_dev = nullptr;
const char* g_status = "not started";

// shaders (device lifetime)
IDirect3DVertexShader9 *g_vs = nullptr, *g_vsEdge = nullptr, *g_vsWeight = nullptr, *g_vsBlend = nullptr;
IDirect3DPixelShader9 *g_psBright = nullptr, *g_psDown = nullptr, *g_psBlur = nullptr, *g_psMask = nullptr, *g_psRadial = nullptr,
                      *g_psFinal = nullptr, *g_psFocus = nullptr, *g_psFxaa = nullptr, *g_psEdge = nullptr, *g_psWeight = nullptr, *g_psBlend = nullptr;
IDirect3DVertexDeclaration9* g_decl = nullptr;
IDirect3DVertexBuffer9* g_vb = nullptr;
IDirect3DTexture9 *g_areaTex = nullptr, *g_searchTex = nullptr;  // managed
bool g_shadersOk = false, g_shadersTried = false;

// targets (default pool)
struct Target {
    IDirect3DTexture9* tex = nullptr;
    IDirect3DSurface9* surf = nullptr;
    UINT w = 0, h = 0;
};
Target g_scene, g_scene2, g_edges, g_weights, g_q1, g_q2, g_e1, g_e2, g_s1, g_s2, g_d1, g_d2, g_focus;
bool g_focusFresh = true;  // next DOF frame starts the focus from scratch (no glide from an old cutscene)
UINT g_w = 0, g_h = 0;
D3DFORMAT g_fmt = D3DFMT_UNKNOWN;
IDirect3DStateBlock9* g_sb = nullptr;

// sun on screen (for the debug marker)
volatile float g_sunX = 0, g_sunY = 0;
// last main-camera matrices, for WorldToScreen (object editor labels)
float g_lastView[16], g_lastProj[16];
D3DVIEWPORT9 g_lastVp = {};
unsigned g_lastW = 0, g_lastH = 0;
DWORD g_lastViewTick = 0;
volatile bool g_sunOn = false;
float g_camFwd[3] = {1, 0, 0};
bool g_camFwdValid = false;

template <class T>
void Rel(T*& p) {
    if (p) p->Release();
    p = nullptr;
}
void Rel(Target& t) {
    Rel(t.surf);
    Rel(t.tex);
    t.w = t.h = 0;
}

bool MakeTarget(Target& t, UINT w, UINT h, D3DFORMAT fmt) {
    if (FAILED(g_dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &t.tex, nullptr)) ||
        FAILED(t.tex->GetSurfaceLevel(0, &t.surf))) {
        Rel(t);
        return false;
    }
    t.w = w;
    t.h = h;
    return true;
}

template <class T>
bool PS(const T& bin, IDirect3DPixelShader9** out) {
    return SUCCEEDED(g_dev->CreatePixelShader(reinterpret_cast<const DWORD*>(bin), out));
}
template <class T>
bool VS(const T& bin, IDirect3DVertexShader9** out) {
    return SUCCEEDED(g_dev->CreateVertexShader(reinterpret_cast<const DWORD*>(bin), out));
}

bool CreateShared() {
    if (g_shadersTried) return g_shadersOk;
    g_shadersTried = true;
    g_shadersOk = VS(ssao::kVS_bin, &g_vs) && VS(post::kSmaaEdgeVS_bin, &g_vsEdge) && VS(post::kSmaaWeightVS_bin, &g_vsWeight) &&
                  VS(post::kSmaaBlendVS_bin, &g_vsBlend) && PS(post::kBright_bin, &g_psBright) && PS(post::kDown_bin, &g_psDown) &&
                  PS(post::kBlur_bin, &g_psBlur) && PS(post::kShaftMask_bin, &g_psMask) && PS(post::kShaftBlur_bin, &g_psRadial) &&
                  PS(post::kFinal_bin, &g_psFinal) && PS(post::kFocus_bin, &g_psFocus) && PS(ssao::kFXAA_bin, &g_psFxaa) && PS(post::kSmaaEdgePS_bin, &g_psEdge) &&
                  PS(post::kSmaaWeightPS_bin, &g_psWeight) && PS(post::kSmaaBlendPS_bin, &g_psBlend);
    if (!g_shadersOk) {
        g_status = "off: the GPU rejected the shaders (needs shader model 3)";
        return false;
    }
    const D3DVERTEXELEMENT9 el[] = {{0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0}, D3DDECL_END()};
    float* v = nullptr;
    if (FAILED(g_dev->CreateVertexDeclaration(el, &g_decl)) ||
        FAILED(g_dev->CreateVertexBuffer(4 * 8, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &g_vb, nullptr)) ||
        FAILED(g_vb->Lock(0, 0, reinterpret_cast<void**>(&v), 0))) {
        g_shadersOk = false;
        return false;
    }
    const float q[8] = {-1, 1, 1, 1, -1, -1, 1, -1};
    std::memcpy(v, q, sizeof(q));
    g_vb->Unlock();
    // SMAA lookup textures: area (RG8 -> A8L8, sampled .ra) and search (R8 -> L8)
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(g_dev->CreateTexture(AREATEX_WIDTH, AREATEX_HEIGHT, 1, 0, D3DFMT_A8L8, D3DPOOL_MANAGED, &g_areaTex, nullptr)) &&
        SUCCEEDED(g_areaTex->LockRect(0, &lr, nullptr, 0))) {
        for (int y = 0; y < AREATEX_HEIGHT; ++y)
            std::memcpy(static_cast<char*>(lr.pBits) + y * lr.Pitch, areaTexBytes + y * AREATEX_PITCH, AREATEX_PITCH);
        g_areaTex->UnlockRect(0);
    }
    if (SUCCEEDED(g_dev->CreateTexture(SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1, 0, D3DFMT_L8, D3DPOOL_MANAGED, &g_searchTex, nullptr)) &&
        SUCCEEDED(g_searchTex->LockRect(0, &lr, nullptr, 0))) {
        for (int y = 0; y < SEARCHTEX_HEIGHT; ++y)
            std::memcpy(static_cast<char*>(lr.pBits) + y * lr.Pitch, searchTexBytes + y * SEARCHTEX_PITCH, SEARCHTEX_PITCH);
        g_searchTex->UnlockRect(0);
    }
    return true;
}

void ReleaseShared() {
    Rel(g_vs), Rel(g_vsEdge), Rel(g_vsWeight), Rel(g_vsBlend);
    Rel(g_psBright), Rel(g_psDown), Rel(g_psBlur), Rel(g_psMask), Rel(g_psRadial), Rel(g_psFinal), Rel(g_psFocus), Rel(g_psFxaa), Rel(g_psEdge),
        Rel(g_psWeight), Rel(g_psBlend);
    Rel(g_decl), Rel(g_vb), Rel(g_areaTex), Rel(g_searchTex);
    g_shadersTried = g_shadersOk = false;
}

// Every state the passes touch, for Capture() / Apply()
bool CreateStateBlock() {
    if (FAILED(g_dev->BeginStateBlock())) return false;
    IDirect3DDevice9* d = g_dev;
    d->SetVertexShader(g_vs);
    d->SetPixelShader(g_psFinal);
    d->SetVertexDeclaration(g_decl);
    d->SetStreamSource(0, g_vb, 0, 8);
    const float zero[4 * 10] = {};
    d->SetVertexShaderConstantF(0, zero, 3);
    d->SetPixelShaderConstantF(0, zero, 10);
    for (DWORD s = 0; s < 7; ++s) {
        d->SetTexture(s, nullptr);
        d->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        d->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        d->SetSamplerState(s, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        d->SetSamplerState(s, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        d->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        d->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, 0);
    }
    static const D3DRENDERSTATETYPE rs[] = {D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHATESTENABLE, D3DRS_ALPHABLENDENABLE,
                                            D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP, D3DRS_CULLMODE, D3DRS_FOGENABLE,
                                            D3DRS_STENCILENABLE, D3DRS_SCISSORTESTENABLE, D3DRS_COLORWRITEENABLE, D3DRS_SRGBWRITEENABLE,
                                            D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_FILLMODE, D3DRS_CLIPPLANEENABLE};
    for (D3DRENDERSTATETYPE r : rs) d->SetRenderState(r, 0);
    D3DVIEWPORT9 vp = {0, 0, 1, 1, 0, 1};
    d->SetViewport(&vp);
    return SUCCEEDED(d->EndStateBlock(&g_sb));
}

bool EnsureTargets(UINT w, UINT h, D3DFORMAT fmt) {
    if (g_scene.tex && g_w == w && g_h == h && g_fmt == fmt) return true;
    ReleaseDefault();
    if (!CreateShared()) return false;
    const UINT qw = (w + 3) / 4, qh = (h + 3) / 4, ew = (w + 7) / 8, eh = (h + 7) / 8;
    const D3DFORMAT c = D3DFMT_A8R8G8B8;
    if (!MakeTarget(g_scene, w, h, fmt) || !MakeTarget(g_scene2, w, h, fmt) || !MakeTarget(g_edges, w, h, c) ||
        !MakeTarget(g_weights, w, h, c) || !MakeTarget(g_q1, qw, qh, c) || !MakeTarget(g_q2, qw, qh, c) || !MakeTarget(g_e1, ew, eh, c) ||
        !MakeTarget(g_e2, ew, eh, c) || !MakeTarget(g_s1, qw, qh, c) || !MakeTarget(g_s2, qw, qh, c) || !MakeTarget(g_d1, qw, qh, c) ||
        !MakeTarget(g_d2, qw, qh, c) || !MakeTarget(g_focus, 1, 1, D3DFMT_A16B16G16R16F) || !CreateStateBlock()) {
        g_status = "off: could not create the render targets";
        LOG("postfx: %s", g_status);
        ReleaseDefault();
        return false;
    }
    g_w = w;
    g_h = h;
    g_fmt = fmt;
    g_status = "on";
    LOG("postfx: targets %ux%u (quarter %ux%u)", w, h, qw, qh);
    return true;
}

// ---------------------------------------------------------------- per-map parameters
Params g_params;
std::string g_map, g_loadedFor = "\x01";
bool g_mapOwn = false;

struct Key {
    const char* name;
    float* p;
    int n;  // components (1 or 3)
};
std::vector<Key> Keys(Params& p) {
    return {{"Exposure", &p.exposure, 1},       {"Contrast", &p.contrast, 1},         {"Saturation", &p.saturation, 1},
            {"Temperature", &p.temperature, 1}, {"Tint", &p.tint, 1},                 {"Lift", p.lift, 3},
            {"Gamma", p.gamma, 3},              {"Gain", p.gain, 3},                  {"Vignette", &p.vignette, 1},
            {"Bloom", &p.bloom, 1},             {"BloomThreshold", &p.bloomThreshold, 1}, {"BloomKnee", &p.bloomKnee, 1},
            {"BloomWide", &p.bloomWide, 1},     {"Shafts", &p.shafts, 1},             {"ShaftColor", p.shaftColor, 3},
            {"SunYaw", &p.sunYaw, 1},           {"SunPitch", &p.sunPitch, 1},         {"ShaftLength", &p.shaftLength, 1},
            {"ShaftDecay", &p.shaftDecay, 1},   {"ShaftRadius", &p.shaftRadius, 1},   {"DofRange", &p.dofRange, 1},
            {"DofStrength", &p.dofStrength, 1}};
}

void ReadSection(const char* sec, Params& p) {
    for (const Key& k : Keys(p)) {
        char buf[96];
        GetPrivateProfileStringA(sec, k.name, "", buf, sizeof(buf), ConfigPath());
        if (!buf[0]) continue;
        float v[3];
        const int got = sscanf(buf, "%f , %f , %f", &v[0], &v[1], &v[2]);
        if (k.n == 1 && got >= 1) *k.p = v[0];
        if (k.n == 3 && got == 3) std::memcpy(k.p, v, sizeof(v));
        if (k.n == 3 && got == 1) k.p[0] = k.p[1] = k.p[2] = v[0];
    }
}

std::string Format(const Key& k) {
    char buf[96];
    if (k.n == 1) snprintf(buf, sizeof(buf), "%.3f", *k.p);
    else snprintf(buf, sizeof(buf), "%.3f, %.3f, %.3f", k.p[0], k.p[1], k.p[2]);
    return buf;
}

void WriteSection(const char* sec, Params& p) {
    for (const Key& k : Keys(p)) WritePrivateProfileStringA(sec, k.name, Format(k).c_str(), ConfigPath());
}

bool SectionExists(const char* sec) {
    char buf[64];
    return GetPrivateProfileSectionA(sec, buf, sizeof(buf), ConfigPath()) > 0;
}

std::string MapSection() { return "PostFX." + g_map; }

void LoadFor(const std::string& map) {
    g_params = Params();
    ReadSection("PostFX", g_params);
    g_mapOwn = !map.empty() && SectionExists(("PostFX." + map).c_str());
    if (g_mapOwn) ReadSection(("PostFX." + map).c_str(), g_params);
    g_loadedFor = map;
    LOG("postfx: map \"%s\" (%s)", map.c_str(), g_mapOwn ? "its own settings" : "defaults");
}

std::string ReadMapName() {
    // *(0x91F858) + 0x1C = current level, +4 = its name. Guarded: absent while loading.
    const uintptr_t mgr = *reinterpret_cast<const volatile uintptr_t*>(0x91F858);
    if (mgr < 0x10000 || IsBadReadPtr(reinterpret_cast<const void*>(mgr + 0x1C), 4)) return "";
    const uintptr_t lvl = *reinterpret_cast<const uintptr_t*>(mgr + 0x1C);
    if (lvl < 0x10000 || IsBadReadPtr(reinterpret_cast<const void*>(lvl + 4), 4)) return "";
    const char* s = *reinterpret_cast<const char* const*>(lvl + 4);
    if (!s || IsBadReadPtr(s, 16)) return "";
    char buf[33];
    int n = 0;
    for (; n < 32 && s[n]; ++n) {
        const char ch = s[n];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) return "";
        buf[n] = ch;
    }
    buf[n] = 0;
    return buf;
}

void UpdateMap() {
    static DWORD next = 0;
    const DWORD now = GetTickCount();
    if (now < next && g_loadedFor != "\x01") return;
    next = now + 500;
    g_map = ReadMapName();
    if (g_map != g_loadedFor) LoadFor(g_map);
}

// ---------------------------------------------------------------- rendering helpers
D3DVIEWPORT9 g_vp;  // the 3D window being processed

void Quad(const Target* t, float scale) {
    // viewport of the window in the target (full-screen proportional) + kVS constants
    D3DVIEWPORT9 v = g_vp;
    v.X = static_cast<DWORD>(g_vp.X * scale);
    v.Y = static_cast<DWORD>(g_vp.Y * scale);
    v.Width = static_cast<DWORD>(std::ceil(g_vp.Width * scale));
    v.Height = static_cast<DWORD>(std::ceil(g_vp.Height * scale));
    if (t) {
        if (v.X + v.Width > t->w) v.Width = t->w - v.X;
        if (v.Y + v.Height > t->h) v.Height = t->h - v.Y;
    }
    v.MinZ = 0;
    v.MaxZ = 1;
    g_dev->SetViewport(&v);
    const float c[12] = {-1.0f / v.Width, 1.0f / v.Height, 0, 0,
                         static_cast<float>(g_vp.Width) / g_w, static_cast<float>(g_vp.Height) / g_h,
                         static_cast<float>(g_vp.X) / g_w, static_cast<float>(g_vp.Y) / g_h,
                         1.0f / g_w, 1.0f / g_h, static_cast<float>(g_w), static_cast<float>(g_h)};
    g_dev->SetVertexShaderConstantF(0, c, 3);
}

void Samp(DWORD s, IDirect3DBaseTexture9* t, bool linear) {
    g_dev->SetTexture(s, t);
    g_dev->SetSamplerState(s, D3DSAMP_MINFILTER, linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
    g_dev->SetSamplerState(s, D3DSAMP_MAGFILTER, linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
}

// one full pass into a target (or the back buffer when t is null and rt given)
void Pass(const Target* t, IDirect3DSurface9* rt, float scale, IDirect3DPixelShader9* ps, const float* c, UINT nc, bool clear = false) {
    g_dev->SetRenderTarget(0, t ? t->surf : rt);
    if (clear) g_dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);
    Quad(t, scale);
    if (c) g_dev->SetPixelShaderConstantF(0, c, nc);
    g_dev->SetPixelShader(ps);
    g_dev->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
}

void Blur(Target& a, Target& b, float scale) {  // a -> b (H) -> a (V)
    const float tx = 1.0f / a.w, ty = 1.0f / a.h;
    const float h[4] = {tx, 0, 0, 0}, v[4] = {0, ty, 0, 0};
    Samp(0, a.tex, true);
    Pass(&b, nullptr, scale, g_psBlur, h, 1);
    Samp(0, b.tex, true);
    Pass(&a, nullptr, scale, g_psBlur, v, 1);
}

bool SunOnScreen(const Frame& f, float* u, float* v, float* vis) {
    const Params& p = g_params;
    const float yaw = p.sunYaw * 0.0174533f, pitch = p.sunPitch * 0.0174533f;
    const float dir[3] = {std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
    float vv[3];
    for (int i = 0; i < 3; ++i) vv[i] = f.view[i * 4] * dir[0] + f.view[i * 4 + 1] * dir[1] + f.view[i * 4 + 2] * dir[2];
    float clip[4];
    for (int i = 0; i < 4; ++i) clip[i] = f.proj[i * 4] * vv[0] + f.proj[i * 4 + 1] * vv[1] + f.proj[i * 4 + 2] * vv[2];
    if (clip[3] <= 1e-4f) return false;
    const float nx = clip[0] / clip[3], ny = clip[1] / clip[3];
    const float m = std::fmax(std::fabs(nx), std::fabs(ny));
    *vis = std::fmin(1.0f, std::fmax(0.0f, (1.6f - m) / 0.6f));
    if (*vis <= 0) return false;
    const float wu = nx * 0.5f + 0.5f, wv = 0.5f - ny * 0.5f;
    *u = (g_vp.X + wu * g_vp.Width) / g_w;
    *v = (g_vp.Y + wv * g_vp.Height) / g_h;
    return true;
}

void Grade(const Params& p, bool on, float* c) {  // c3..c6 (16 floats)
    if (!on) {
        const float n[16] = {1, 1, 1, 0, 0, 0, 0, 0, 1, 1, 1, 0, 1, 1, 1, 0};
        std::memcpy(c, n, sizeof(n));
        return;
    }
    c[0] = std::pow(2.0f, p.exposure);
    c[1] = p.contrast;
    c[2] = p.saturation;
    c[3] = 0;
    for (int i = 0; i < 3; ++i) c[4 + i] = p.lift[i];
    c[7] = 0;
    for (int i = 0; i < 3; ++i) c[8 + i] = 1.0f / std::fmax(p.gamma[i], 0.05f);
    c[11] = 0;
    // white balance: warm = more red, less blue; tint = green vs magenta; keep luminance
    float wb[3] = {1 + 0.10f * p.temperature, 1 + 0.08f * p.tint, 1 - 0.10f * p.temperature};
    const float l = 0.299f * wb[0] + 0.587f * wb[1] + 0.114f * wb[2];
    for (int i = 0; i < 3; ++i) c[12 + i] = p.gain[i] * wb[i] / l;
    c[15] = 0;
}

}  // namespace

// ---------------------------------------------------------------- public
bool AnyOn() { return g_cfg.bloom || g_cfg.colorGrading || g_cfg.sunShafts || g_cfg.sharpen || g_cfg.dof || g_cfg.fxaa || g_cfg.underwaterLook || gfx::MsaaDroppedForAo(); }
bool AAOn(bool msaa) { return g_cfg.fxaa == 2 || (g_cfg.fxaa == 1 && !msaa) || (gfx::MsaaDroppedForAo() && !msaa); }
int AAType() { return gfx::MsaaDroppedForAo() ? 1 : g_cfg.aaType; }
const char* Status() { return g_status; }
Params& Current() { return g_params; }
const char* MapName() { return g_map.c_str(); }
bool MapHasOwn() { return g_mapOwn; }
void SaveForMap() {
    if (g_map.empty()) return;
    WriteSection(MapSection().c_str(), g_params);
    g_mapOwn = true;
    LOG("postfx: saved [%s]", MapSection().c_str());
}
void SaveDefault() {
    WriteSection("PostFX", g_params);
    LOG("postfx: saved [PostFX] (defaults for every map)");
}
void Revert() { LoadFor(g_map); }
std::string Export() {
    std::string s = "[" + (g_map.empty() ? std::string("PostFX") : MapSection()) + "]\r\n";
    for (const Key& k : Keys(g_params)) s += std::string(k.name) + "=" + Format(k) + "\r\n";
    return s;
}
bool WorldToScreen(const float* p, float* x, float* y, float* dist) {
    if (!g_lastViewTick) return false;
    float v[3];
    for (int i = 0; i < 3; ++i)
        v[i] = g_lastView[i * 4] * p[0] + g_lastView[i * 4 + 1] * p[1] + g_lastView[i * 4 + 2] * p[2] + g_lastView[i * 4 + 3];
    float c[4];
    for (int i = 0; i < 4; ++i) c[i] = g_lastProj[i * 4] * v[0] + g_lastProj[i * 4 + 1] * v[1] + g_lastProj[i * 4 + 2] * v[2] + g_lastProj[i * 4 + 3];
    if (dist) *dist = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (c[3] <= 1e-3f) return false;
    const float nx = c[0] / c[3], ny = c[1] / c[3];
    if (std::fabs(nx) > 1.05f || std::fabs(ny) > 1.05f) return false;
    *x = g_lastVp.X + (nx * 0.5f + 0.5f) * g_lastVp.Width;
    *y = g_lastVp.Y + (0.5f - ny * 0.5f) * g_lastVp.Height;
    return true;
}
// the main 3D view's vertical half field of view (radians), from the last projection, or 0
float HalfFovY() {
    if (!g_lastViewTick || !(g_lastProj[5] > 0.05f)) return 0.0f;
    return std::atan(1.0f / g_lastProj[5]);
}
bool CameraPos(float* out) {
    if (!g_lastViewTick) return false;
    // view = [R | t] rows; camera = -R^T t
    for (int j = 0; j < 3; ++j)
        out[j] = -(g_lastView[0 * 4 + j] * g_lastView[3] + g_lastView[1 * 4 + j] * g_lastView[7] + g_lastView[2 * 4 + j] * g_lastView[11]);
    return true;
}
bool SunScreen(float* x, float* y) {
    *x = g_sunX;
    *y = g_sunY;
    return g_sunOn;
}
// A real cutscene: Harry in his "cinematic" state (118). (0.16 used "the follow camera is not
// driving the view", which is also true of the many scripted path cameras during play, so DOF
// blurred ordinary gameplay views.)
bool InCutscene() {
    const uintptr_t h = *reinterpret_cast<const volatile uintptr_t*>(0x917034);
    if (h < 0x10000 || IsBadReadPtr(reinterpret_cast<const void*>(h + 0x3DC), 2)) return false;
    return *reinterpret_cast<const int16_t*>(h + 0x3DC) == 118 && mousecam::SinceFollow() > 0.2;
}
void PointSunAtView() {
    if (!g_camFwdValid) return;
    g_params.sunYaw = std::atan2(g_camFwd[1], g_camFwd[0]) * 57.29578f;
    g_params.sunPitch = std::asin(std::fmax(-1.0f, std::fmin(1.0f, g_camFwd[2]))) * 57.29578f;
}

void OnDevice(IDirect3DDevice9* dev) {
    if (dev != g_dev) {
        ReleaseDefault();
        ReleaseShared();
        g_dev = dev;
    }
}

void ReleaseDefault() {
    Target* all[] = {&g_scene, &g_scene2, &g_edges, &g_weights, &g_q1, &g_q2, &g_e1, &g_e2, &g_s1, &g_s2, &g_d1, &g_d2, &g_focus};
    for (Target* t : all) Rel(*t);
    g_focusFresh = true;
    Rel(g_sb);
    g_w = g_h = 0;
}

int g_debugView = 0;  // [Debug] PostView: 1 = the shafts alone, 2 = the bloom alone

// [Debug] DumpKey=1: PostTest=bloom,grading,shafts,sharpen,dof (0/1 each) and PostReload=1 (re-read
// the [PostFX] sections), checked once a second, for scripted A/B screenshots
void DebugOverride() {
    static DWORD next = 0;
    if (!g_cfg.debugDumpKey || GetTickCount() < next) return;
    next = GetTickCount() + 1000;
    char buf[64];
    GetPrivateProfileStringA("Debug", "PostTest", "", buf, sizeof(buf), ConfigPath());
    int v[5];
    if (sscanf(buf, "%d,%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3], &v[4]) == 5) {
        g_cfg.bloom = v[0], g_cfg.colorGrading = v[1], g_cfg.sunShafts = v[2], g_cfg.sharpen = v[3], g_cfg.dof = v[4];
    }
    g_debugView = GetPrivateProfileIntA("Debug", "PostView", 0, ConfigPath());
    if (GetPrivateProfileIntA("Debug", "PostSunAtView", 0, ConfigPath())) {
        WritePrivateProfileStringA("Debug", "PostSunAtView", "0", ConfigPath());
        PointSunAtView();
        g_params.sunPitch += 12.0f;
        LOG("postfx: sun put at the view: yaw %.1f pitch %.1f (forward %.3f %.3f %.3f)", g_params.sunYaw, g_params.sunPitch, g_camFwd[0],
            g_camFwd[1], g_camFwd[2]);
    }
    if (GetPrivateProfileIntA("Debug", "PostReload", 0, ConfigPath())) {
        WritePrivateProfileStringA("Debug", "PostReload", "0", ConfigPath());
        LoadFor(g_map);
    }
}

char g_summary[96] = "not run";
DWORD g_summaryTick = 0;
void Note(const char* what) {
    lstrcpynA(g_summary, what, sizeof(g_summary));
    g_summaryTick = GetTickCount();
}

// the main camera of the frame, for WorldToScreen / CameraPos (object labels, the spring view):
// recorded every frame, also with every post effect off (up to 0.35 it was only taken in Apply, so
// those views drew nothing unless bloom, AA or the like was on)
void NoteView(const Frame& f) {
    if (!f.view) return;
    // camera forward (world) = -(third row of the view rotation)
    g_camFwd[0] = -f.view[8], g_camFwd[1] = -f.view[9], g_camFwd[2] = -f.view[10];
    g_camFwdValid = true;
    std::memcpy(g_lastView, f.view, sizeof(g_lastView));
    std::memcpy(g_lastProj, f.proj, sizeof(g_lastProj));
    g_lastVp = *reinterpret_cast<const D3DVIEWPORT9*>(f.vp);
    g_lastW = f.w, g_lastH = f.h;
    g_lastViewTick = GetTickCount();
}

// [Graphics] UnderwaterLook: with the camera under the water the map's own grade eases (0.25 s) toward
// the underwater one: darker, blue-green, less colour, a heavier vignette, more glow, no sun shafts,
// and the far blurred (the cutscene depth of field, focused on what is in front: the murk). The game's
// own underwater areas tint and fog the same way.
// 0.53: under quicksand (the camera below the mud Harry sinks in) the same, in a deep murky brown
float g_uw = 0.0f;
DWORD g_uwTick = 0;
bool g_mud = false;  // the look easing in / out is the mud's
Params Underwater(const Params& p, float k) {
    Params q = p;
    auto mix = [k](float a, float b) { return a + (b - a) * k; };
    q.exposure = mix(p.exposure, p.exposure - (g_mud ? 0.55f : 0.2f));
    q.contrast = mix(p.contrast, g_mud ? 0.85f : 0.92f);
    q.saturation = mix(p.saturation, g_mud ? 0.5f : 0.62f);
    q.temperature = mix(p.temperature, g_mud ? 0.7f : -0.6f);
    const float wl[3] = {0.0f, 0.025f, 0.05f}, wg[3] = {0.55f, 0.88f, 1.05f};
    const float ml[3] = {0.045f, 0.026f, 0.008f}, mg[3] = {0.78f, 0.54f, 0.3f};
    const float* lift = g_mud ? ml : wl;
    const float* gain = g_mud ? mg : wg;
    for (int i = 0; i < 3; ++i) q.lift[i] = mix(p.lift[i], lift[i]), q.gain[i] = mix(p.gain[i], gain[i]);
    q.vignette = mix(p.vignette, g_mud ? 0.85f : 0.6f);
    q.bloom = mix(p.bloom, std::max(p.bloom, 0.5f));
    q.bloomThreshold = mix(p.bloomThreshold, 0.5f);
    q.shafts = mix(p.shafts, 0.0f);
    q.dofRange = mix(p.dofRange, g_mud ? 0.12f : 0.3f);
    q.dofStrength = mix(p.dofStrength, 1.0f);
    return q;
}

void Apply(const Frame& f) {
    UpdateMap();
    DebugOverride();
    NoteView(f);
    {
        float cam[3];
        static const bool test = GetPrivateProfileIntA("Debug", "UnderwaterTest", 0, ConfigPath()) != 0;  // the look forced on (tests)
        float fwd[3];
        const bool camOk = CameraPos(cam) || ssao::MainCamera(cam, fwd);  // (the frame's view may be missing: the last one known)
        const bool mudNow = g_cfg.underwaterLook && camOk && headlook::CameraInMud(cam);
        const bool uwNow = mudNow || (g_cfg.underwaterLook && (test || (camOk && water::CameraUnderwater(cam))));
        if (uwNow) g_mud = mudNow;  // (fading out: the look it had)
        static bool was = false;
        if (uwNow != was) was = uwNow, LOG("postfx: camera %s the %s", uwNow ? "under" : "out of", g_mud ? "mud" : "water");
        const DWORD now = GetTickCount();
        const float dt = g_uwTick ? std::min(0.1f, (now - g_uwTick) / 1000.0f) : 0.0f;
        g_uwTick = now;
        g_uw = uwNow ? std::min(1.0f, g_uw + dt / 0.25f) : std::max(0.0f, g_uw - dt / 0.25f);
    }
    const Params uwp = g_uw > 0 ? Underwater(g_params, g_uw) : g_params;
    const Params& p = uwp;
    const bool aa = AAOn(f.msaa);
    const bool dofNow = (g_cfg.dof && f.depthValid && InCutscene()) || (g_uw > 0.3f && f.depthValid);
    const bool post = g_cfg.bloom || g_cfg.colorGrading || g_cfg.sunShafts || g_cfg.sharpen || dofNow || g_uw > 0;
    g_sunOn = false;
    if (!aa && !post) return Note("nothing on");
    g_dev = f.dev;
    D3DSURFACE_DESC rd;
    f.rt->GetDesc(&rd);
    if (!EnsureTargets(f.w, f.h, rd.Format)) return Note("FAILED: could not create its targets");
    IDirect3DDevice9* d = g_dev;
    g_vp = *reinterpret_cast<const D3DVIEWPORT9*>(f.vp);
    g_sb->Capture();

    const RECT r = {static_cast<LONG>(g_vp.X), static_cast<LONG>(g_vp.Y), static_cast<LONG>(g_vp.X + g_vp.Width),
                    static_cast<LONG>(g_vp.Y + g_vp.Height)};
    if (FAILED(d->StretchRect(f.rt, &r, g_scene.surf, &r, D3DTEXF_NONE))) {
        g_sb->Apply();
        return Note("FAILED: StretchRect of the scene");
    }
    d->SetDepthStencilSurface(nullptr);
    d->SetVertexShader(g_vs);
    d->SetVertexDeclaration(g_decl);
    d->SetStreamSource(0, g_vb, 0, 8);
    static const DWORD off[][2] = {{D3DRS_ZENABLE, 0}, {D3DRS_ZWRITEENABLE, 0}, {D3DRS_ALPHATESTENABLE, 0}, {D3DRS_ALPHABLENDENABLE, 0},
                                   {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_FOGENABLE, 0}, {D3DRS_STENCILENABLE, 0},
                                   {D3DRS_SCISSORTESTENABLE, 0}, {D3DRS_COLORWRITEENABLE, 0xF}, {D3DRS_SRGBWRITEENABLE, 0},
                                   {D3DRS_SEPARATEALPHABLENDENABLE, 0}, {D3DRS_FILLMODE, D3DFILL_SOLID}, {D3DRS_CLIPPLANEENABLE, 0}};
    for (const auto& s : off) d->SetRenderState(static_cast<D3DRENDERSTATETYPE>(s[0]), s[1]);
    for (DWORD s = 0; s < 6; ++s) {
        d->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        d->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        d->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        d->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, 0);
    }
    const float texel[4] = {1.0f / f.w, 1.0f / f.h, 0, 0};
    const float rtm[4] = {1.0f / f.w, 1.0f / f.h, static_cast<float>(f.w), static_cast<float>(f.h)};

    // ---- anti-aliasing
    IDirect3DTexture9* src = g_scene.tex;
    if (aa) {
        Target* out = post ? &g_scene2 : nullptr;
        if (AAType() == 1) {
            d->SetVertexShader(g_vsEdge);
            Samp(0, g_scene.tex, true);
            Pass(&g_edges, nullptr, 1.0f, g_psEdge, rtm, 1, true);
            d->SetVertexShader(g_vsWeight);
            Samp(0, g_edges.tex, true);
            Samp(1, g_areaTex, true);
            Samp(2, g_searchTex, false);
            Pass(&g_weights, nullptr, 1.0f, g_psWeight, rtm, 1, true);
            d->SetVertexShader(g_vsBlend);
            Samp(0, g_scene.tex, true);
            Samp(1, g_weights.tex, true);
            Samp(2, nullptr, false);
            Pass(out, f.rt, 1.0f, g_psBlend, rtm, 1);
            d->SetVertexShader(g_vs);
        } else {
            Samp(2, g_scene.tex, true);
            Pass(out, f.rt, 1.0f, g_psFxaa, texel, 1);
            Samp(2, nullptr, false);
        }
        if (!post) {
            d->SetRenderTarget(0, f.rt);
            g_sb->Apply();
            return Note(AAType() == 1 ? "smaa" : "fxaa");
        }
        src = g_scene2.tex;
    }

    // ---- bloom
    const float qs = 0.25f, es = 0.125f;
    if (g_cfg.bloom && p.bloom > 0) {
        const float c[4] = {1.0f / f.w, 1.0f / f.h, p.bloomThreshold, p.bloomKnee};
        Samp(0, src, true);
        Pass(&g_q1, nullptr, qs, g_psBright, c, 1, true);
        Blur(g_q1, g_q2, qs);
        const float c2[4] = {1.0f / g_q1.w, 1.0f / g_q1.h, 0, 0};
        Samp(0, g_q1.tex, true);
        Pass(&g_e1, nullptr, es, g_psDown, c2, 1, true);
        Blur(g_e1, g_e2, es);
    }

    // ---- sun shafts
    float su = 0, sv = 0, vis = 0;
    const bool shafts = g_cfg.sunShafts && p.shafts > 0 && f.view && SunOnScreen(f, &su, &sv, &vis);
    if (g_cfg.debugDumpKey) {
        static DWORD nextLog = 0;
        if (GetTickCount() >= nextLog) {
            nextLog = GetTickCount() + 3000;
            LOG("postfx: view %s, sun yaw %.0f pitch %.0f -> %s (%.2f, %.2f) vis %.2f, depth %s", f.view ? "yes" : "no", p.sunYaw,
                p.sunPitch, shafts ? "on screen" : "off screen", su, sv, vis, f.depthValid ? "readable" : "not readable");
        }
    }
    if (shafts) {
        g_sunX = su * f.w;
        g_sunY = sv * f.h;
        g_sunOn = true;
        const float farZ = std::fabs(1.0f + f.A) > 1e-6f ? f.B / (1.0f + f.A) : 1e6f;
        const float c[16] = {1.0f / f.w, 1.0f / f.h, 0.99999f, f.depthValid ? 0.0f : 1.0f,
                             su, sv, p.shaftRadius, static_cast<float>(f.w) / f.h,
                             f.A, f.B, std::fmin(std::fabs(farZ) * 0.3f, 40.0f), 60.0f,
                             0, g_debugView == 4 ? 1.0f : 0.0f, 0, 0};
        Samp(0, src, true);
        Samp(1, f.depthValid ? f.depth : nullptr, false);
        Pass(&g_s1, nullptr, qs, g_psMask, c, 4, true);
        Samp(1, nullptr, false);
        if (g_debugView != 3 && g_debugView != 4) {  // (3: show the mask itself, 4: its terms)
        const float r1[8] = {su, sv, p.shaftLength, p.shaftDecay, 1.0f / 8.0f, 0, 0, 0};
        Samp(0, g_s1.tex, true);
        Pass(&g_s2, nullptr, qs, g_psRadial, r1, 2, true);
        const float r2[8] = {su, sv, p.shaftLength / 16.0f, 0.985f, 1.0f / 10.0f, 0, 0, 0};
        Samp(0, g_s2.tex, true);
        Pass(&g_s1, nullptr, qs, g_psRadial, r2, 2);
        }
    }

    // ---- depth of field source
    if (dofNow) {
        Samp(0, src, true);
        Pass(&g_d1, nullptr, qs, g_psDown, texel, 1, true);
        Blur(g_d1, g_d2, qs);
        Blur(g_d1, g_d2, qs);
        // focus distance: nearest subject in the middle, eased over ~0.3 s (alpha blend over last frame's)
        static DWORD lastDof = 0;
        if (GetTickCount() - lastDof > 500) g_focusFresh = true;  // a new cutscene: don't glide from the last one
        lastDof = GetTickCount();
        const float fc[8] = {f.A, f.B, 1.5f, g_focusFresh ? 1.0f : 0.15f,
                             (g_vp.X + g_vp.Width * 0.5f) / f.w, (g_vp.Y + g_vp.Height * 0.5f) / f.h,
                             g_vp.Width * 0.22f / f.w, g_vp.Height * 0.28f / f.h};
        g_focusFresh = false;
        d->SetRenderTarget(0, g_focus.surf);
        const D3DVIEWPORT9 one = {0, 0, 1, 1, 0, 1};
        d->SetViewport(&one);
        const float vc[8] = {-1.0f, 1.0f, 0, 0, 1, 1, 0, 0};
        d->SetVertexShaderConstantF(0, vc, 2);
        d->SetPixelShaderConstantF(0, fc, 2);
        Samp(0, f.depth, false);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        d->SetPixelShader(g_psFocus);
        d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        Samp(0, nullptr, false);
    }

    // ---- final
    float c[40] = {};
    c[0] = texel[0], c[1] = texel[1], c[2] = g_cfg.sharpen ? g_cfg.sharpenStrength : 0.0f;
    c[4] = g_cfg.bloom ? p.bloom : 0.0f, c[5] = p.bloomWide, c[6] = shafts ? p.shafts * vis : 0.0f, c[7] = dofNow ? p.dofStrength : 0.0f;
    const bool grade = g_cfg.colorGrading || g_uw > 0;
    c[8] = p.shaftColor[0], c[9] = p.shaftColor[1], c[10] = p.shaftColor[2], c[11] = grade ? (g_cfg.colorGrading ? p.vignette : p.vignette * g_uw) : 0.0f;
    if (!g_cfg.colorGrading && g_uw > 0) {  // grading off: only the underwater part, from neutral
        Params n;
        n.exposure = 0, n.contrast = 1, n.saturation = 1, n.temperature = 0, n.tint = 0;
        for (int i = 0; i < 3; ++i) n.lift[i] = 0, n.gamma[i] = 1, n.gain[i] = 1;
        n.vignette = 0;
        Grade(Underwater(n, g_uw), true, c + 12);
    } else {
        Grade(p, grade, c + 12);
    }
    c[28] = f.A, c[29] = f.B, c[30] = p.dofRange, c[31] = 0;
    c[32] = static_cast<float>(g_vp.X) / f.w, c[33] = static_cast<float>(g_vp.Y) / f.h;
    c[34] = static_cast<float>(f.w) / g_vp.Width, c[35] = static_cast<float>(f.h) / g_vp.Height;
    c[36] = (g_vp.X + g_vp.Width * 0.5f) / f.w, c[37] = (g_vp.Y + g_vp.Height * 0.5f) / f.h;
    c[38] = g_debugView >= 3 ? 1.0f : static_cast<float>(g_debugView);
    Samp(0, src, false);
    Samp(1, g_q1.tex, true);
    Samp(2, g_e1.tex, true);
    Samp(3, g_s1.tex, true);
    Samp(4, g_d1.tex, true);
    Samp(5, dofNow ? f.depth : nullptr, false);
    Samp(6, dofNow ? g_focus.tex : nullptr, false);
    d->SetSamplerState(6, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    d->SetSamplerState(6, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    Pass(nullptr, f.rt, 1.0f, g_psFinal, c, 10);
    Samp(6, nullptr, false);
    if (g_cfg.debugDumpKey) {  // (debug) average of the quarter targets, every few seconds
        static DWORD nextDump = 0;
        if (GetTickCount() >= nextDump) {
            nextDump = GetTickCount() + 3000;
            auto avg = [&](Target& t, const char* name) {
                IDirect3DSurface9* sys = nullptr;
                if (FAILED(d->CreateOffscreenPlainSurface(t.w, t.h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr))) return;
                const HRESULT hr = d->GetRenderTargetData(t.surf, sys);
                D3DLOCKED_RECT lr;
                double sum[3] = {};
                if (SUCCEEDED(hr) && SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
                    for (UINT y = 0; y < t.h; ++y)
                        for (UINT x = 0; x < t.w; ++x) {
                            const uint8_t* px = static_cast<const uint8_t*>(lr.pBits) + y * lr.Pitch + x * 4;
                            sum[0] += px[2], sum[1] += px[1], sum[2] += px[0];
                        }
                    sys->UnlockRect();
                }
                const double n = static_cast<double>(t.w) * t.h;
                LOG("postfx: %s %ux%u hr %08lX avg %.1f %.1f %.1f", name, t.w, t.h, static_cast<unsigned long>(hr), sum[0] / n, sum[1] / n,
                    sum[2] / n);
                sys->Release();
            };
            avg(g_q1, "bloom 1/4");
            avg(g_s1, "shafts");
        }
    }
    for (DWORD s = 0; s < 6; ++s) d->SetTexture(s, nullptr);
    d->SetRenderTarget(0, f.rt);
    g_sb->Apply();
    char sum[96];
    std::snprintf(sum, sizeof(sum), "%s%s%s%s%s%s%s", aa ? (AAType() == 1 ? "smaa " : "fxaa ") : "", g_cfg.bloom ? "bloom " : "",
                  shafts ? "shafts " : "", dofNow ? "dof " : "", g_cfg.colorGrading ? "grading " : "", g_cfg.sharpen ? "sharpen " : "",
                  f.depthValid ? "(depth ok)" : "(no depth)");
    Note(sum);
}

const char* Summary() {
    if (GetTickCount() - g_summaryTick > 1500) return "not run in the last second";
    return g_summary;
}

// ---------------------------------------------------------------- F1 tab
void DrawDebugTab() {
    const float sc = menu::Scale();
    Params& p = g_params;
    ImGui::Text("Map: %s", g_map.empty() ? "(not in a level)" : g_map.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled(g_mapOwn ? "  - its own settings [PostFX.%s]" : "  - using the defaults [PostFX]%s", g_mapOwn ? g_map.c_str() : "");
    ImGui::TextDisabled("Effects: bloom %s, grading %s, sun shafts %s, sharpening %s, DOF %s (switch them in Graphics)",
                        g_cfg.bloom ? "on" : "off", g_cfg.colorGrading ? "on" : "off", g_cfg.sunShafts ? "on" : "off",
                        g_cfg.sharpen ? "on" : "off", g_cfg.dof ? "on" : "off");
    if (ImGui::CollapsingHeader("Water reflection (what the hi-res water reflects)")) {
        // the reflection render surface (global 0x923C28; +4/+8 size, +0x2C its texture, +0x30 clear colour)
        const uintptr_t rs = *reinterpret_cast<const volatile uintptr_t*>(0x923C28);
        IDirect3DResource9* res = nullptr;
        if (rs > 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(rs), 0x34)) res = *reinterpret_cast<IDirect3DResource9* const*>(rs + 0x2C);
        if (res && !IsBadReadPtr(res, 4)) {
            const D3DRESOURCETYPE type = res->GetType();
            IDirect3DTexture9* tex = nullptr;
            if (type == D3DRTYPE_TEXTURE) {
                tex = static_cast<IDirect3DTexture9*>(static_cast<IDirect3DBaseTexture9*>(res));
            } else if (type == D3DRTYPE_SURFACE) {
                void* c = nullptr;
                if (SUCCEEDED(static_cast<IDirect3DSurface9*>(res)->GetContainer(IID_IDirect3DTexture9, &c)) && c) {
                    tex = static_cast<IDirect3DTexture9*>(c);
                    tex->Release();  // the surface keeps it alive
                }
            }
            ImGui::Text("%dx%d (%s)", *reinterpret_cast<const int*>(rs + 4), *reinterpret_cast<const int*>(rs + 8),
                        type == D3DRTYPE_TEXTURE ? "texture" : type == D3DRTYPE_SURFACE ? "surface" : "other");
            if (tex) ImGui::Image(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(tex))), ImVec2(256 * sc, 256 * sc));
        } else {
            ImGui::TextDisabled("No reflection surface (hi-res water off, or no water in this map yet).");
        }
    }
    if (ImGui::Button("Save for this map") && !g_map.empty()) SaveForMap();
    ImGui::SameLine();
    if (ImGui::Button("Save as default (all maps)")) SaveDefault();
    ImGui::SameLine();
    if (ImGui::Button("Revert")) Revert();
    ImGui::SameLine();
    if (ImGui::Button("Copy parameters")) {
        const std::string s = Export();
        ImGui::SetClipboardText(s.c_str());
        LOG("postfx: copied to the clipboard:\n%s", s.c_str());
    }
    menu::Help("'Copy parameters' puts this map's block on the clipboard (and in ptlefix.log), ready to paste in a message.");

    auto F = [&](const char* label, float* v, float lo, float hi, const char* fmt = "%.2f") {
        ImGui::SetNextItemWidth(260 * sc);
        ImGui::SliderFloat(label, v, lo, hi, fmt);
    };
    auto C3 = [&](const char* label, float* v, float lo, float hi) {
        ImGui::SetNextItemWidth(260 * sc);
        ImGui::SliderFloat3(label, v, lo, hi, "%.2f");
    };
    ImGui::SeparatorText("Colour grading");
    F("Exposure (stops)", &p.exposure, -2, 2);
    F("Contrast", &p.contrast, 0.5f, 1.6f);
    F("Saturation", &p.saturation, 0, 2);
    F("Temperature", &p.temperature, -1, 1);
    F("Tint (magenta - green)", &p.tint, -1, 1);
    C3("Lift (shadows) R G B", p.lift, -0.2f, 0.2f);
    C3("Gamma (mid-tones) R G B", p.gamma, 0.5f, 2.0f);
    C3("Gain (highlights) R G B", p.gain, 0.5f, 1.5f);
    F("Vignette", &p.vignette, 0, 1);
    ImGui::SeparatorText("Bloom");
    F("Bloom", &p.bloom, 0, 2);
    F("Threshold", &p.bloomThreshold, 0, 1);
    F("Soft knee", &p.bloomKnee, 0, 0.5f);
    F("Wide glow", &p.bloomWide, 0, 2);
    ImGui::SeparatorText("Sun shafts");
    F("Shafts", &p.shafts, 0, 2);
    C3("Shaft colour", p.shaftColor, 0, 1.5f);
    F("Sun direction (yaw)", &p.sunYaw, -180, 180, "%.0f deg");
    F("Sun height (pitch)", &p.sunPitch, -10, 90, "%.0f deg");
    if (ImGui::Button("Put the sun where the camera looks")) PointSunAtView();
    menu::Help("Turn the camera toward the sun painted in the sky, close the menu if needed to aim, open it again and "
               "press this. The marker shows where the shafts come from.");
    static bool marker = true;
    ImGui::SameLine();
    ImGui::Checkbox("Show sun marker", &marker);
    F("Shaft length", &p.shaftLength, 0.2f, 1.0f);
    F("Shaft decay", &p.shaftDecay, 0.85f, 0.99f, "%.3f");
    F("Sky radius around the sun", &p.shaftRadius, 0.1f, 1.5f);
    ImGui::SeparatorText("Depth of field (cutscenes)");
    F("In-focus range", &p.dofRange, 0.05f, 1.0f);
    F("Blur strength", &p.dofStrength, 0, 1);
    ImGui::TextDisabled("Cutscene now: %s", InCutscene() ? "yes" : "no");
    if (marker) {
        float x, y;
        if (SunScreen(&x, &y)) {
            ImDrawList* dl = ImGui::GetForegroundDrawList();
            dl->AddCircle(ImVec2(x, y), 14 * sc, IM_COL32(255, 220, 80, 255), 24, 2.5f * sc);
            dl->AddCircle(ImVec2(x, y), 3 * sc, IM_COL32(255, 220, 80, 255), 8, 2.0f * sc);
        }
    }
}

}  // namespace postfx
