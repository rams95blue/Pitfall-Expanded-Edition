#include "viewport.h"

#include <cmath>
#include <cstring>

#include "../../third_party/imgui/imgui.h"

namespace studio {
namespace {

struct V {
    float x, y, z;
    D3DCOLOR c;
};
constexpr DWORD kFvf = D3DFVF_XYZ | D3DFVF_DIFFUSE;

void Identity(float* m) {
    std::memset(m, 0, 64);
    m[0] = m[5] = m[10] = m[15] = 1;
}
// right-handed look-at, row vectors (D3D)
void LookAt(const float* eye, const float* at, float* m) {
    float z[3] = {eye[0] - at[0], eye[1] - at[1], eye[2] - at[2]};
    float l = std::sqrt(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
    for (float& v : z) v /= l > 1e-6f ? l : 1;
    const float up[3] = {0, 0, 1};
    float x[3] = {up[1] * z[2] - up[2] * z[1], up[2] * z[0] - up[0] * z[2], up[0] * z[1] - up[1] * z[0]};
    l = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
    for (float& v : x) v /= l > 1e-6f ? l : 1;
    const float y[3] = {z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0]};
    Identity(m);
    for (int i = 0; i < 3; ++i) m[i * 4 + 0] = x[i], m[i * 4 + 1] = y[i], m[i * 4 + 2] = z[i];
    m[12] = -(x[0] * eye[0] + x[1] * eye[1] + x[2] * eye[2]);
    m[13] = -(y[0] * eye[0] + y[1] * eye[1] + y[2] * eye[2]);
    m[14] = -(z[0] * eye[0] + z[1] * eye[1] + z[2] * eye[2]);
}
void Perspective(float fovY, float aspect, float zn, float zf, float* m) {
    std::memset(m, 0, 64);
    const float ys = 1.0f / std::tan(fovY * 0.5f), xs = ys / aspect;
    m[0] = xs, m[5] = ys, m[10] = zf / (zn - zf), m[11] = -1, m[14] = zn * zf / (zn - zf);
}

}  // namespace

void Viewport::SetMesh(const Mesh* m) {
    mesh_ = m;
    upload_ = true;
    if (m) Frame();
}

void Viewport::Frame() {
    if (!mesh_) return;
    for (int k = 0; k < 3; ++k) tgt_[k] = (mesh_->lo[k] + mesh_->hi[k]) * 0.5f;
    const float dx = mesh_->hi[0] - mesh_->lo[0], dy = mesh_->hi[1] - mesh_->lo[1];
    dist_ = std::fmax(30.0f, std::sqrt(dx * dx + dy * dy) * 0.7f);
    yaw_ = 0.8f, pitch_ = 0.6f;
}
void Viewport::FrameOn(const float* p, float radius) {
    std::memcpy(tgt_, p, 12);
    dist_ = std::fmax(8.0f, radius * 3);
}
void Viewport::Target(float* out) const { std::memcpy(out, tgt_, 12); }

void Viewport::ReleaseDeviceObjects() {
    if (rts_) rts_->Release(), rts_ = nullptr;
    if (rt_) rt_->Release(), rt_ = nullptr;
    if (ds_) ds_->Release(), ds_ = nullptr;
    rtW_ = rtH_ = 0;
}

bool Viewport::Ensure(UINT w, UINT h) {
    if (!dev_) return false;
    if (rt_ && rtW_ == w && rtH_ == h) return true;
    ReleaseDeviceObjects();
    if (FAILED(dev_->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &rt_, nullptr)) ||
        FAILED(rt_->GetSurfaceLevel(0, &rts_)) || FAILED(dev_->CreateDepthStencilSurface(w, h, D3DFMT_D24X8, D3DMULTISAMPLE_NONE, 0, TRUE, &ds_, nullptr))) {
        ReleaseDeviceObjects();
        return false;
    }
    rtW_ = w, rtH_ = h;
    return true;
}

void Viewport::Upload() {
    upload_ = false;
    if (vb_) vb_->Release(), vb_ = nullptr;
    tris_ = 0;
    if (!mesh_ || !dev_ || mesh_->index.empty()) return;
    const size_t n = mesh_->index.size();
    if (FAILED(dev_->CreateVertexBuffer(static_cast<UINT>(n * sizeof(V)), D3DUSAGE_WRITEONLY, kFvf, D3DPOOL_MANAGED, &vb_, nullptr))) return;
    V* out = nullptr;
    if (FAILED(vb_->Lock(0, 0, reinterpret_cast<void**>(&out), 0))) return;
    // per triangle: its vertices' baked colour, darkened by how much the face turns from a light above
    const float L[3] = {0.35f, 0.25f, 0.9f};
    for (size_t t = 0; t + 2 < n; t += 3) {
        const MeshVertex* p[3] = {&mesh_->verts[mesh_->index[t]], &mesh_->verts[mesh_->index[t + 1]], &mesh_->verts[mesh_->index[t + 2]]};
        const float a[3] = {p[1]->x - p[0]->x, p[1]->y - p[0]->y, p[1]->z - p[0]->z}, b[3] = {p[2]->x - p[0]->x, p[2]->y - p[0]->y, p[2]->z - p[0]->z};
        float nn[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        const float l = std::sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
        const float d = l > 1e-9f ? std::fabs(nn[0] * L[0] + nn[1] * L[1] + nn[2] * L[2]) / l : 1.0f;
        const float k = 0.55f + 0.45f * d;
        for (int i = 0; i < 3; ++i) {
            const D3DCOLOR c = p[i]->color;
            const int r = static_cast<int>(((c >> 16) & 0xFF) * k), g = static_cast<int>(((c >> 8) & 0xFF) * k), bl = static_cast<int>((c & 0xFF) * k);
            out[t + i] = {p[i]->x, p[i]->y, p[i]->z, D3DCOLOR_XRGB(r, g, bl)};
        }
    }
    vb_->Unlock();
    tris_ = static_cast<UINT>(n / 3);
}

void Viewport::Render() {
    IDirect3DSurface9 *oldRt = nullptr, *oldDs = nullptr;
    dev_->GetRenderTarget(0, &oldRt);
    dev_->GetDepthStencilSurface(&oldDs);
    D3DVIEWPORT9 oldVp;
    dev_->GetViewport(&oldVp);
    IDirect3DStateBlock9* sb = nullptr;
    dev_->CreateStateBlock(D3DSBT_ALL, &sb);
    dev_->SetRenderTarget(0, rts_);
    dev_->SetDepthStencilSurface(ds_);
    const D3DVIEWPORT9 vp = {0, 0, rtW_, rtH_, 0, 1};
    dev_->SetViewport(&vp);
    dev_->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, D3DCOLOR_XRGB(96, 120, 150), 1.0f, 0);
    if (vb_ && tris_) {
        float w[16];
        Identity(w);
        dev_->SetTransform(D3DTS_WORLD, reinterpret_cast<D3DMATRIX*>(w));
        dev_->SetTransform(D3DTS_VIEW, reinterpret_cast<D3DMATRIX*>(view_));
        dev_->SetTransform(D3DTS_PROJECTION, reinterpret_cast<D3DMATRIX*>(proj_));
        dev_->SetVertexShader(nullptr);
        dev_->SetPixelShader(nullptr);
        dev_->SetFVF(kFvf);
        dev_->SetTexture(0, nullptr);
        dev_->SetRenderState(D3DRS_LIGHTING, FALSE);
        dev_->SetRenderState(D3DRS_ZENABLE, TRUE);
        dev_->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
        dev_->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        dev_->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        dev_->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        dev_->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        dev_->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        dev_->SetStreamSource(0, vb_, 0, sizeof(V));
        // in pieces: drivers cap one call's primitives
        for (UINT at = 0; at < tris_; at += 60000) dev_->DrawPrimitive(D3DPT_TRIANGLELIST, at * 3, tris_ - at < 60000 ? tris_ - at : 60000);
    }
    if (sb) sb->Apply(), sb->Release();
    dev_->SetRenderTarget(0, oldRt);
    dev_->SetDepthStencilSurface(oldDs);
    dev_->SetViewport(&oldVp);
    if (oldRt) oldRt->Release();
    if (oldDs) oldDs->Release();
}

bool Viewport::Project(const float* p, float* sx, float* sy) const {
    float v[4], c[4];
    for (int i = 0; i < 4; ++i) v[i] = p[0] * view_[i] + p[1] * view_[4 + i] + p[2] * view_[8 + i] + view_[12 + i];
    for (int i = 0; i < 4; ++i) c[i] = v[0] * proj_[i] + v[1] * proj_[4 + i] + v[2] * proj_[8 + i] + v[3] * proj_[12 + i];
    if (c[3] <= 0.05f) return false;
    const float nx = c[0] / c[3], ny = c[1] / c[3];
    if (std::fabs(nx) > 1.2f || std::fabs(ny) > 1.2f) return false;
    *sx = imgX_ + (nx * 0.5f + 0.5f) * imgW_;
    *sy = imgY_ + (0.5f - ny * 0.5f) * imgH_;
    return true;
}

int Viewport::Draw(float w, float h, const std::vector<Marker>& markers, int selected, const std::function<void(int, const float*)>& moved) {
    if (w < 32 || h < 32) return -1;
    if (upload_) Upload();
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    imgX_ = at.x, imgY_ = at.y, imgW_ = w, imgH_ = h;
    // camera
    const float eye[3] = {tgt_[0] + std::cos(yaw_) * std::cos(pitch_) * dist_, tgt_[1] + std::sin(yaw_) * std::cos(pitch_) * dist_,
                          tgt_[2] + std::sin(pitch_) * dist_};
    LookAt(eye, tgt_, view_);
    Perspective(1.0f, w / h, std::fmax(0.5f, dist_ * 0.01f), dist_ * 40 + 2000, proj_);
    if (Ensure(static_cast<UINT>(w), static_cast<UINT>(h))) {
        Render();
        ImGui::Image(reinterpret_cast<ImTextureID>(rt_), ImVec2(w, h));
    } else {
        ImGui::Dummy(ImVec2(w, h));
    }
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(at, ImVec2(at.x + w, at.y + h), true);
    int clicked = -1;
    float best = 14.0f * 14.0f;
    for (const Marker& m : markers) {
        float sx, sy;
        if (!Project(m.pos, &sx, &sy)) continue;
        const bool sel = m.id == selected;
        dl->AddCircleFilled(ImVec2(sx, sy), sel ? 6.0f : 4.0f, m.color, 10);
        dl->AddCircle(ImVec2(sx, sy), sel ? 7.0f : 4.5f, sel ? IM_COL32(255, 255, 255, 255) : IM_COL32(0, 0, 0, 160), 10, sel ? 2.0f : 1.0f);
        if (sel && m.label) dl->AddText(ImVec2(sx + 9, sy - 7), IM_COL32(255, 255, 255, 255), m.label);
        const float dx = io.MousePos.x - sx, dy = io.MousePos.y - sy;
        if (hovered && dx * dx + dy * dy < best) {
            best = dx * dx + dy * dy;
            clicked = m.id;
        }
        if (hovered && m.label && dx * dx + dy * dy < 49) ImGui::SetTooltip("%s", m.label);
    }
    dl->PopClipRect();
    // input: left drag orbits, right drag pans, wheel zooms, Ctrl + left drag moves the selection
    int result = -1;
    if (hovered && ImGui::IsMouseClicked(0)) {
        if (io.KeyCtrl && selected >= 0) drag_ = selected;
        else result = clicked;
    }
    if (drag_ >= 0 && ImGui::IsMouseDown(0)) {
        for (const Marker& m : markers)
            if (m.id == drag_) {
                // move on the marker's height: the mouse ray against the plane z = its z
                const float nx = (io.MousePos.x - imgX_) / imgW_ * 2 - 1, ny = 1 - (io.MousePos.y - imgY_) / imgH_ * 2;
                const float vx = nx / proj_[0], vy = ny / proj_[5];  // view-space direction (z = -1)
                float d[3];
                for (int i = 0; i < 3; ++i) d[i] = view_[i * 4] * vx + view_[i * 4 + 1] * vy - view_[i * 4 + 2];
                if (std::fabs(d[2]) > 1e-4f) {
                    const float t = (m.pos[2] - eye[2]) / d[2];
                    if (t > 0) {
                        const float np[3] = {eye[0] + d[0] * t, eye[1] + d[1] * t, m.pos[2]};
                        if (moved) moved(drag_, np);
                    }
                }
            }
    } else {
        drag_ = -1;
    }
    if (hovered && drag_ < 0) {
        if (ImGui::IsMouseDragging(0) && !io.KeyCtrl) {
            yaw_ -= io.MouseDelta.x * 0.008f;
            pitch_ = std::fmin(1.5f, std::fmax(-1.2f, pitch_ + io.MouseDelta.y * 0.008f));
        }
        if (ImGui::IsMouseDragging(1)) {
            const float k = dist_ * 0.0025f;
            const float rx = -std::sin(yaw_), ry = std::cos(yaw_);
            tgt_[0] += (-io.MouseDelta.x * rx) * k, tgt_[1] += (-io.MouseDelta.x * ry) * k;
            tgt_[2] += io.MouseDelta.y * k;
        }
        if (io.MouseWheel != 0) dist_ = std::fmax(2.0f, dist_ * std::pow(0.85f, io.MouseWheel));
    }
    return result;
}

}  // namespace studio
