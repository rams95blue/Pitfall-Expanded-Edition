#include "mesh.h"

#include <cstring>

namespace studio {
namespace {

struct R {
    const uint8_t* d;
    size_t n, p = 0;
    bool ok = true;
    bool Need(size_t k) {
        if (p + k > n) ok = false;
        return ok;
    }
    uint32_t u32() {
        if (!Need(4)) return 0;
        const uint32_t v = d[p] | d[p + 1] << 8 | d[p + 2] << 16 | static_cast<uint32_t>(d[p + 3]) << 24;
        p += 4;
        return v;
    }
    uint16_t u16(size_t at) const { return static_cast<uint16_t>(d[at] | d[at + 1] << 8); }
    uint8_t u8() { return Need(1) ? d[p++] : 0; }
};

}  // namespace

bool Mesh::Read(const uint8_t* data, size_t size, std::string& err) {
    verts.clear(), index.clear(), parts.clear();
    R r{data, size};
    r.p = 6;
    while (r.p < size && data[r.p]) name.push_back(static_cast<char>(data[r.p++]));
    ++r.p;
    r.u8();
    r.u32();  // scale
    const uint32_t ng = r.u32();
    if (!r.ok || ng > 65536) {
        err = "not a model";
        return false;
    }
    bool first = true;
    for (uint32_t g = 0; g < ng && r.ok; ++g) {
        r.u32();  // node
        const uint32_t np = r.u32();
        if (np > 65536) break;
        for (uint32_t pi = 0; pi < np && r.ok; ++pi) {
            MeshPart part;
            part.shader = r.u32();
            const uint32_t flags = r.u32();
            r.u32();  // batches
            part.first = static_cast<uint32_t>(index.size() / 3);
            const bool comp = flags & 0x10;
            bool skinned = false;
            for (;;) {
                const uint8_t op = r.u8();
                if (!r.ok) break;
                if (op == 6) break;
                if (op == 1) {
                    r.Need(3), r.p += 3;
                    continue;
                }
                if (op == 2 || op == 4) {
                    skinned = true;
                    continue;
                }
                if (op == 3 || op == 5) {
                    skinned = false;
                    continue;
                }
                if (op != 0) {
                    r.ok = false;
                    break;
                }
                const uint32_t nv = r.u32();
                if (nv > 1000000 || !r.Need(static_cast<size_t>(nv) * (comp ? 8 : 16))) {
                    r.ok = false;
                    break;
                }
                const uint32_t base = static_cast<uint32_t>(verts.size());
                verts.resize(base + nv);
                for (uint32_t i = 0; i < nv; ++i) {
                    MeshVertex& v = verts[base + i];
                    if (comp) {
                        v.x = static_cast<int16_t>(r.u16(r.p + i * 8));
                        v.y = static_cast<int16_t>(r.u16(r.p + i * 8 + 2));
                        v.z = static_cast<int16_t>(r.u16(r.p + i * 8 + 4));
                    } else {
                        std::memcpy(&v.x, data + r.p + i * 16, 12);
                    }
                    v.color = 0xFFB0B0B0u;
                    v.u = v.v = 0;
                }
                r.p += static_cast<size_t>(nv) * (comp ? 8 : 16);
                if (flags & 2) {
                    if (!r.Need(static_cast<size_t>(nv) * (comp ? 4 : 8))) break;
                    for (uint32_t i = 0; i < nv; ++i) {
                        MeshVertex& v = verts[base + i];
                        if (comp) {
                            v.u = static_cast<int16_t>(r.u16(r.p + i * 4)) / 4096.0f;
                            v.v = static_cast<int16_t>(r.u16(r.p + i * 4 + 2)) / 4096.0f;
                        } else {
                            std::memcpy(&v.u, data + r.p + i * 8, 8);
                        }
                    }
                    r.p += static_cast<size_t>(nv) * (comp ? 4 : 8);
                }
                if (flags & 4) {
                    if (!r.Need(static_cast<size_t>(nv) * 4)) break;
                    for (uint32_t i = 0; i < nv; ++i) {
                        const uint8_t* c = data + r.p + i * 4;  // RGBA
                        verts[base + i].color = 0xFF000000u | static_cast<uint32_t>(c[0]) << 16 | static_cast<uint32_t>(c[1]) << 8 | c[2];
                    }
                    r.p += static_cast<size_t>(nv) * 4;
                }
                if (flags & 8) r.Need(static_cast<size_t>(nv) * 4), r.p += static_cast<size_t>(nv) * 4;
                if (skinned) r.Need(static_cast<size_t>(nv) * 4), r.p += static_cast<size_t>(nv) * 4;
                std::vector<uint32_t> idx;
                if ((flags & 0x20) && !(flags & 0x10000000)) {
                    const uint32_t ni = r.u32();
                    if (ni > 4000000 || !r.Need(static_cast<size_t>(ni) * 2)) break;
                    for (uint32_t i = 0; i < ni; ++i) idx.push_back(r.u16(r.p + i * 2));
                    r.p += static_cast<size_t>(ni) * 2;
                } else {
                    for (uint32_t i = 0; i < nv; ++i) idx.push_back(i);
                }
                for (size_t i = 0; i + 2 < idx.size(); ++i) {  // strip -> triangles
                    uint32_t a = idx[i], b = idx[i + 1], c = idx[i + 2];
                    if (a == b || b == c || a == c || a >= nv || b >= nv || c >= nv) continue;
                    if (i & 1) std::swap(a, b);
                    index.push_back(base + a), index.push_back(base + b), index.push_back(base + c);
                }
                for (uint32_t i = 0; i < nv; ++i) {
                    const MeshVertex& v = verts[base + i];
                    const float q[3] = {v.x, v.y, v.z};
                    for (int k = 0; k < 3; ++k) {
                        if (first || q[k] < lo[k]) lo[k] = q[k];
                        if (first || q[k] > hi[k]) hi[k] = q[k];
                    }
                    first = false;
                }
            }
            part.count = static_cast<uint32_t>(index.size() / 3) - part.first;
            if (part.count) parts.push_back(part);
        }
    }
    if (index.empty()) {
        err = r.ok ? "no triangles" : "damaged model";
        return false;
    }
    return true;
}

}  // namespace studio
