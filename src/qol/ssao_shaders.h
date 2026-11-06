// HLSL for the ambient occlusion pass (ssao.cpp). Compiled ahead of time by tools/shaders/build.sh
// (Microsoft's d3dcompiler_47 under Wine) into ssao_shaders_bin.h.
#pragma once

namespace ssao {

// Quad over the viewport (the 3D window, letterboxed in cutscenes). c0.xy = D3D9 half-pixel
// offset in clip units (-1/vw, +1/vh); c1 = window size and origin as fractions of the screen,
// so uv addresses the full-screen textures.
inline const char kVS[] = R"(
float4 hp : register(c0);
float4 win : register(c1);
struct VO { float4 p : POSITION; float2 uv : TEXCOORD0; };
VO main(float2 p : POSITION) {
    VO o;
    o.p = float4(p + hp.xy, 0, 1);
    o.uv = (p * float2(0.5, -0.5) + 0.5) * win.xy + win.zw;
    return o;
}
)";

// Shared helpers. s0 = scene depth (INTZ, point). The world camera is a right-handed
// perspective projection (D3DXMatrixPerspectiveFovRH): z_clip = A*z + B, w = -z, so the view
// distance of a depth-buffer value d is B / (d + A).
#define PTLE_SSAO_COMMON                                                                        \
    "sampler2D depthTex : register(s0);\n"                                                     \
    "float4 P0 : register(c0);\n" /* A, B, 1/projX, 1/projY */                                 \
    "float4 P1 : register(c1);\n" /* full-res texel (1/w, 1/h), radius, intensity */           \
    "float4 P2 : register(c2);\n" /* fade start, fade end, bias, max screen radius (uv) */     \
    "float4 P3 : register(c3);\n" /* AO texel (1/aw, 1/ah), strength, unused */                \
    "float4 P4 : register(c4);\n" /* window origin (uv), 1 / window size (uv) */               \
    "float Dist(float2 uv) { return P0.y / (tex2Dlod(depthTex, float4(uv, 0, 0)).r + P0.x); }\n" \
    "float3 Pos(float2 uv, float d) { return float3((((uv - P4.xy) * P4.zw) * float2(2, -2) + float2(-1, 1)) * P0.zw * d, d); }\n"

// Pass 1 (half resolution, A16B16G16R16F target): r = visibility, g = view distance,
// b/a = the view-space normal's x/y (z is recovered: the normal faces the camera), for the blur.
// Normal from the depth buffer (the smaller of the left/right and up/down differences, so
// silhouettes do not smear), then NS samples (6, 8 or 12: the quality setting, one shader each)
// on a golden-angle spiral, rotated per pixel by a 4x4 Bayer pattern (removed again by the 4x4
// blur in pass 2). Each sample adds the cosine of the angle between the normal and the direction
// to it (minus a bias), fading with distance. The spiral directions are constants (folded by the
// compiler), so a pixel pays for one sin/cos pair, and pixels past the fade distance (most of a
// wide view) stop right after reading their depth.
inline const char kAO[] = PTLE_SSAO_COMMON R"(
#ifndef NS
#define NS 12
#endif
float Bayer2(float2 a) { a = floor(a); return frac(a.x * 0.5 + a.y * a.y * 0.75); }
float Bayer4(float2 a) { return Bayer2(0.5 * a) * 0.25 + Bayer2(a); }

float4 main(float2 uv : TEXCOORD0, float2 vpos : VPOS) : COLOR0 {
    // A half-resolution pixel centre falls exactly on the corner of 4 full-resolution depth
    // texels, where point sampling rounds either way: neighbouring columns then read depths one
    // texel apart and, on surfaces seen edge-on, get very different normals (stripes). Use the
    // centre of the top-left texel of the 2x2 block instead.
    uv = (floor(uv / P1.xy - 0.5) + 0.5) * P1.xy;
    float dc = Dist(uv);
    [branch] if (dc >= P2.y) return float4(1, dc, 0, 0);  // past the fade: no occlusion, normal = facing
    float3 pc = Pos(uv, dc);
    float R = P1.z;
    // radius in uv units at this distance (projX/2 per unit at distance 1, times the window size), capped
    float2 rUV = min(R / dc * 0.5 / P0.zw / P4.zw, P2.ww);
    // The normal comes from depth differences a fair part of the radius apart (up to 10 pixels),
    // not from the neighbouring pixels: characters are made of flat faces, and each face's own
    // normal gave each face its own occlusion, with hard seams along the edges between faces (worst
    // in cutscenes' close-ups). Measured wider, the normal turns smoothly across the edges; on a
    // flat surface it is the same.
    float span = clamp(rUV.y / P1.y * 0.3, 1, 10);
    float2 t = P1.xy * span;
    float3 pr = Pos(uv + float2(t.x, 0), Dist(uv + float2(t.x, 0)));
    float3 pl = Pos(uv - float2(t.x, 0), Dist(uv - float2(t.x, 0)));
    float3 pd = Pos(uv + float2(0, t.y), Dist(uv + float2(0, t.y)));
    float3 pu = Pos(uv - float2(0, t.y), Dist(uv - float2(0, t.y)));
    // both sides on the same surface: the difference across (smooth over the faces between);
    // a depth jump on one side (an outline): the other side only, so outlines do not smear
    float jr = abs(pr.z - pc.z), jl = abs(pc.z - pl.z), jd = abs(pd.z - pc.z), ju = abs(pc.z - pu.z);
    float3 dx = max(jr, jl) < 2 * min(jr, jl) + 0.02 * dc ? (pr - pl) * 0.5 : lerp(pc - pl, pr - pc, step(jr, jl));
    float3 dy = max(jd, ju) < 2 * min(jd, ju) + 0.02 * dc ? (pd - pu) * 0.5 : lerp(pc - pu, pd - pc, step(jd, ju));
    // a degenerate normal (both differences parallel or zero) normalized to NaN, which the blur
    // spread as black pixels on the outlines: the direction to the camera stands in for it
    float3 cr = cross(dx, dy);
    float cl = dot(cr, cr);
    float3 n = cl > 1e-12 ? cr * rsqrt(max(cl, 1e-30)) : -normalize(pc);
    n *= 1 - 2 * step(0, dot(n, pc));  // face the camera

    float ang = Bayer4(vpos) * 6.2831853;
    float2 rot = float2(cos(ang), sin(ang));
    float sum = 0;
    float2 d0, suv;
    float3 v;
    float vv;
#define SAMPLE(i)                                                                  \
    d0 = float2(cos(i * 2.3999632), sin(i * 2.3999632)) * ((i + 0.5) / NS);        \
    suv = uv + float2(d0.x * rot.x - d0.y * rot.y, d0.x * rot.y + d0.y * rot.x) * rUV; \
    v = Pos(suv, Dist(suv)) - pc;                                                  \
    vv = dot(v, v);                                                                \
    sum += max(0, dot(v, n) * rsqrt(vv + 1e-6) - P2.z) * saturate(1 - vv / (R * R));
    SAMPLE(0) SAMPLE(1) SAMPLE(2) SAMPLE(3) SAMPLE(4) SAMPLE(5)
#if NS > 6
    SAMPLE(6) SAMPLE(7)
#endif
#if NS > 8
    SAMPLE(8) SAMPLE(9) SAMPLE(10) SAMPLE(11)
#endif
    float vis = saturate(1 - P1.w * sum * (2.0 / NS));
    // detail smaller than the sampling can resolve (far away: the radius covers few pixels)
    // only aliases into stripes, so fade the occlusion out below ~14 px of radius
    float rpx = rUV.y / P1.y;
    vis = lerp(1, vis, saturate((rpx - 6) / 8));
    return float4(vis, dc, n.x, n.y);
}
)";

// Pass 2 (full resolution, multiplied into the back buffer; pixels it would not change are
// discarded): 4x4 blur of the half-resolution
// result (which removes the 4x4 sample-rotation pattern), faded out with distance, scaled by the
// strength. A tap counts only if it lies on the centre pixel's surface: its 3D position must be
// close to the centre's tangent plane and its normal similar. Unlike comparing depths, that holds
// for ground seen at a grazing angle and walls seen edge-on, where a depth test rejected the rows
// above and below and left the pattern as thin horizontal / vertical lines.
inline const char kComposite[] = PTLE_SSAO_COMMON R"(
sampler2D aoTex : register(s1);
sampler2D maskTex : register(s3);  // see-through coverage (blended draws), when c5.x = 1
float4 P5 : register(c5);

float3 Nrm(float2 xy) { return float3(xy, -sqrt(saturate(1 - dot(xy, xy)))); }

float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float dc = Dist(uv);
    float dbg = step(0.5, P3.w);  // debug views write the result instead of multiplying it in
    // nothing to darken past the fade distance: skip the pixel (no taps, no blend write; with
    // MSAA the multiply-blend would otherwise touch every sample of every pixel on screen)
    [branch] if (dc >= P2.y && dbg == 0) { clip(-1); return float4(1, 1, 1, 1); }
    float3 pc = Pos(uv, dc);
    float3 nc = Nrm(tex2Dlod(aoTex, float4(uv, 0, 0)).ba);
    float tol = 0.02 * dc + 0.04;
    float sum = 0, wsum = 0, sum2 = 0, wsum2 = 0;
    float4 s;
    float2 tuv;
    float3 dv;
    float w;
    // the plane test allows ~11 degrees of normal error (0.2 per unit along the surface): normals
    // estimated from depth are noisy on surfaces seen edge-on (as in 0.32). sum2: the taps at about
    // this pixel's distance, for the outline pixels no tap passes the plane test for.
#define TAP(x, y)                                                                         \
    tuv = uv + float2(x - 1.5, y - 1.5) * P3.xy;                                          \
    s = tex2Dlod(aoTex, float4(tuv, 0, 0));                                               \
    dv = Pos(tuv, s.g) - pc;                                                              \
    w = saturate(1 - abs(dot(nc, dv)) / (tol + 0.2 * length(dv))) *                       \
        saturate(dot(nc, Nrm(s.ba)) * 1.6 - 0.6) + 1e-4;                                  \
    sum += s.r * w;                                                                       \
    wsum += w;                                                                            \
    w = saturate(1 - abs(s.g - dc) / (3 * tol)) + 1e-4;                                   \
    sum2 += s.r * w;                                                                      \
    wsum2 += w;
    TAP(0, 0) TAP(1, 0) TAP(2, 0) TAP(3, 0) TAP(0, 1) TAP(1, 1) TAP(2, 1) TAP(3, 1)
    TAP(0, 2) TAP(1, 2) TAP(2, 2) TAP(3, 2) TAP(0, 3) TAP(1, 3) TAP(2, 3) TAP(3, 3)
    float vis = sum / wsum, sv2 = sum2 / wsum2;
    vis = (vis >= 0 && vis <= 1) ? vis : 1;  // a NaN from any tap: leave the pixel alone (it showed black)
    sv2 = (sv2 >= 0 && sv2 <= 1) ? sv2 : 1;
    // Only where no tap at all passed the plane test (wsum is then the 16 x 1e-4 floor: an outline
    // pixel against something far behind), the average of unrelated taps gave it the background's
    // occlusion in half-resolution blocks (the "pixelated edges"): there the taps at its distance
    // are used, or none. Any pixel with a tap on its surface keeps 0.32's blur untouched.
    float fb = lerp(1, sv2, saturate((wsum2 - 0.0016) * 20));
    vis = lerp(fb, vis, saturate((wsum - 0.0016) * 40));
    vis = lerp(vis, 1, saturate((dc - P2.x) / (P2.y - P2.x)));
    vis = lerp(1, vis, P3.z);
    // waterfalls, smoke, glass: nothing behind them shows its occlusion through them
    [branch] if (P5.x > 0.5) {
        float4 m = tex2Dlod(maskTex, float4(uv, 0, 0));
        vis = lerp(vis, 1, saturate(max(m.a, max(m.r, max(m.g, m.b))) * 1.5));
    }
    // debug (P3.w = 2): the reconstructed view distance as stripes, 1 unit per stripe
    vis = lerp(vis, frac(dc), step(1.5, P3.w));
    clip(0.996 - vis + dbg);  // unoccluded: leave the pixel alone
    return float4(vis, vis, vis, 1);
}
)";

// Torch light (ssao.cpp): the torch Harry holds lights what is around it and casts shadows. Per
// pixel of the 3D window: its position from the depth (as above), the light at c5.xyz (same view
// space: x right, y up, z = distance ahead), radius c5.w. The normal comes from the depth like the
// AO's; the shadow from a short march along the ray to the light through the depth buffer (a
// surface nearer the camera than the ray, but not by more than c7.z: something between them).
// Output for the blend "dest * src.rgb + dest * src.a": rgb = the light's added brightness, a = 1 -
// the shadow's darkening.
inline const char kTorch[] = PTLE_SSAO_COMMON R"(
float4 L5 : register(c5);  // light position (view space), radius
float4 L6 : register(c6);  // colour, intensity
float4 L7 : register(c7);  // shadow darkening, steps (unused), thickness, flicker
float2 UV(float3 p) {      // view space -> texture uv (the inverse of Pos)
    float2 ndc = p.xy / p.z / P0.zw;
    return (ndc * float2(0.5, -0.5) + 0.5) / P4.zw + P4.xy;
}
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float dc = Dist(uv);
    float3 pc = Pos(uv, dc);
    float3 l = L5.xyz - pc;
    float d = length(l);
    [branch] if (d >= L5.w || dc >= P2.y) { clip(-1); return float4(0, 0, 0, 1); }
    float2 t = P1.xy;
    float3 pr = Pos(uv + float2(t.x, 0), Dist(uv + float2(t.x, 0)));
    float3 pl = Pos(uv - float2(t.x, 0), Dist(uv - float2(t.x, 0)));
    float3 pd = Pos(uv + float2(0, t.y), Dist(uv + float2(0, t.y)));
    float3 pu = Pos(uv - float2(0, t.y), Dist(uv - float2(0, t.y)));
    float3 dx = lerp(pc - pl, pr - pc, step(abs(pr.z - pc.z), abs(pc.z - pl.z)));
    float3 dy = lerp(pc - pu, pd - pc, step(abs(pd.z - pc.z), abs(pc.z - pu.z)));
    float3 cr = cross(dx, dy);
    float cl = dot(cr, cr);
    float3 n = cl > 1e-12 ? cr * rsqrt(cl) : -normalize(pc);
    n *= 1 - 2 * step(0, dot(n, pc));
    float3 ld = l / d;
    float ndl = saturate(dot(n, ld) * 0.85 + 0.15);
    float att = 1 - d / L5.w;
    att *= att;
    // shadow: 10 steps from just off the surface to just short of the light. Each blocked step
    // counts in gradually (how far the surface is in front of the ray point, and how far within
    // the thickness), so a shadow's edge is a soft ramp: the hard on/off steps made straight seams
    // across characters along the rows where the steps crossed an outline.
    float vis = 1;
    float3 s0 = pc + n * (0.02 * dc + 0.05);
    [loop] for (int i = 1; i <= 10; ++i) {
        float3 q = lerp(s0, L5.xyz, i / 11.0);
        [branch] if (q.z > 0.5) {
            float2 suv = UV(q);
            float sd = Dist(suv);
            float gap = q.z - sd;  // > 0: the depth buffer has a surface in front of the ray point
            float g0 = 0.08 + 0.01 * q.z;
            vis -= 0.22 * smoothstep(g0, g0 + 0.25 + 0.02 * q.z, gap) * (1 - smoothstep(L7.z * 0.6, L7.z, gap));
        }
    }
    vis = saturate(vis);
    float light = L6.w * att * ndl * vis * L7.w;
    float dark = L7.x * att * (1 - vis);
    return float4(L6.rgb * light, 1 - dark);
}
)";

// FXAA (the compact "FXAA 2" variant): s2 = copy of the back buffer (linear), c0.xy = 1 / size.
// Replaces MSAA while ambient occlusion is on (a multisampled depth buffer cannot be read in D3D9).
inline const char kFXAA[] = R"(
sampler2D colorTex : register(s2);
float4 T : register(c0);
float Luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float3 C(float2 uv) { return tex2Dlod(colorTex, float4(uv, 0, 0)).rgb; }
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float3 m = C(uv);
    float lNW = Luma(C(uv + float2(-1, -1) * T.xy)), lNE = Luma(C(uv + float2(1, -1) * T.xy));
    float lSW = Luma(C(uv + float2(-1, 1) * T.xy)), lSE = Luma(C(uv + float2(1, 1) * T.xy));
    float lM = Luma(m);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    float2 dir = float2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));
    float reduce = max((lNW + lNE + lSW + lSE) * (0.25 * 0.125), 1.0 / 128.0);
    float rcpMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * rcpMin, -8.0, 8.0) * T.xy;
    float3 a = 0.5 * (C(uv + dir * (1.0 / 3.0 - 0.5)) + C(uv + dir * (2.0 / 3.0 - 0.5)));
    float3 b = a * 0.5 + 0.25 * (C(uv - dir * 0.5) + C(uv + dir * 0.5));
    float lB = Luma(b);
    float useA = step(lB, lMin - 1e-5) + step(lMax + 1e-5, lB);
    float3 aa = lerp(b, a, saturate(useA));
    // only edges: leave pixels with little local contrast alone (FXAA 3.11 thresholds), so
    // texture detail is not softened
    float edge = step(max(0.0625, 0.166 * lMax), lMax - lMin);
    return float4(lerp(m, aa, edge), 1);
}
)";

// AO probe (F1 > Gameplay > Testing "Probe the AO"): what the pass reads, as images. r = the view
// distance from the depth (1 / (1 + d / 20): white near, dark far, black = nothing), g = the
// see-through mask, b = the half-resolution occlusion (pass 1, before the blur).
inline const char kDump[] = PTLE_SSAO_COMMON R"(
sampler2D aoTex : register(s1);
sampler2D maskTex : register(s3);
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float d = Dist(uv);
    float4 m = tex2Dlod(maskTex, float4(uv, 0, 0));
    float a = tex2Dlod(aoTex, float4(uv, 0, 0)).r;
    return float4(1 / (1 + max(d, 0) / 20), saturate(max(m.a, max(m.r, max(m.g, m.b))) * 1.5), a, 1);
}
)";

// RESZ check (once per device): the largest depth at a few points of the window, into a 1x1
// target that is read back. All zero = the driver accepted the resolve but did nothing.
inline const char kProbe[] = R"(
sampler2D depthTex : register(s0);
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float m = 0;
    [unroll] for (int y = 1; y < 4; ++y)
        [unroll] for (int x = 1; x < 4; ++x)
            m = max(m, tex2Dlod(depthTex, float4(x * 0.25, y * 0.25, 0, 0)).r);
    return float4(m, m, m, 1);
}
)";


// 0.62.2 the hi-res water's shoreline (water.cpp ShorePass), drawn over each see-through water patch right after
// it: its flat rectangle at the surface's base height, with the game's world-view-projection (c88..c91) and the
// patch's height offset (c64.y). Where the bottom under the surface is shallow the scene as it was before the
// water (s6) is drawn back over the water, so the water fades out towards the land along an edge the water's
// texture layer (s2, sampled twice and subtracted: zero on average) pushes in and out, with a faint foam line.
// (0.62.0/.1 did this inside the water's own pixel shader: on NVIDIA with DXVK that shader turns solid blue
// whenever a texture coordinate is computed in it.)
// 0.62.3 wet Harry (wet.cpp): drawn again over each of Harry's draws while he is wet, with the game's own vertex
// shader (its light in COLOR0, the texture coordinates in TEXCOORD0), depth EQUAL, blended as dst * alpha + rgb:
// the outfit darker (alpha), the skin (told by its colour in the texture: warm, pinkish, bright) less so and with
// a sheen where the light is strongest (rgb). c0: wetness, outfit factor, skin factor, sheen strength.
inline const char kWetPS[] = R"(
sampler2D tex : register(s0);
float4 W : register(c0);
float4 main(float2 uv : TEXCOORD0, float4 diff : COLOR0) : COLOR {
    float3 c = tex2D(tex, uv).rgb;
    float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b));
    float sat = (mx - mn) / max(mx, 0.001);
    float rg = c.r - c.g, gb = c.g - c.b;
    float skin = saturate(rg * 8 - 0.6) * saturate(gb * 8) * saturate((rg - gb * 0.8) * 10 + 0.5) * saturate((mx - 0.5) * 5) *
                 saturate(1 - abs(sat - 0.4) * 3);
    skin = smoothstep(0.35, 0.75, skin);
    float k = W.x;
    float dark = lerp(1, lerp(W.y, W.z, skin), k);
    float lum = dot(diff.rgb, float3(0.333, 0.333, 0.334));
    float sheen = k * W.w * pow(saturate(lum * 1.1), 5) * (0.3 + 0.7 * skin);
    return float4(sheen * float3(0.95, 0.97, 1.0), dark);
}
)";
inline const char kShoreVS[] = R"(
float4 wvp[4] : register(c88);
float4 ofs : register(c64);
struct VO { float4 p : POSITION; float4 w : TEXCOORD0; };
VO main(float3 p : POSITION) {
    float4 q = float4(p.x, p.y, p.z + ofs.y, 1);
    VO o;
    o.p = float4(dot(q, wvp[0]), dot(q, wvp[1]), dot(q, wvp[2]), dot(q, wvp[3]));
    o.w = float4(q.xyz, o.p.w);
    return o;
}
)";
inline const char kShorePS[] = R"(
sampler2D layer : register(s2);
sampler2D depthTex : register(s5);
sampler2D bgTex : register(s6);
float4 S0 : register(c200);  // projection A, B (view distance = B / (d - A)), 1/width, 1/height
float4 S1 : register(c201);  // eye height, 1/band depth, foam, edge noise (units)
float4 S2 : register(c202);  // noise scale (1/units), its drift x, y, land search radius (uv at 10 units away)
float4 S3 : register(c203);  // darkening towards the edge (mud), depth scale, 0, 0
float4 HP : register(c204);  // Harry: x, y, z (his feet, in the water mesh's own space, as w), 1 (0: no Harry)
float4 EY : register(c205);  // the eye, in the same space
float Land(float h) { return saturate((0.6 - h) / 0.5) * saturate((h + 2.0) / 0.5); }
// how likely the scene at uv is land, for a surface pixel at w (view distance w.w): how deep the bottom is under
// the surface there (vertically), and 0.63.1: not Harry. Swimming, his body is just under the surface and his head
// just above it, both looked like land, and the water around him faded in a dark jagged halo. The scene point is
// put back in the world along the pixel's ray; a point in the column Harry stands in is his.
float LandAt(float2 uv, float4 w, float hgt) {
    float k = S0.y / (tex2D(depthTex, uv).r - S0.x) / w.w;
    float3 p = EY.xyz + (w.xyz - EY.xyz) * k;
    float2 dxy = p.xy - HP.xy;
    float his = HP.w * step(HP.z - 0.5, p.z) * step(p.z, HP.z + 6.5) * step(dot(dxy, dxy), 4.0);
    return Land((k - 1) * hgt) * (1 - his);
}
float Depth(float2 uv, float zw, float hgt) {
    float zs = S0.y / (tex2D(depthTex, uv).r - S0.x);
    return (zs / zw - 1) * hgt;
}
float4 main(float4 w : TEXCOORD0, float2 vp : VPOS) : COLOR {
    float2 uv = (vp + 0.5) * S0.zw;
    // 0.63.1: S1.x is now the eye's height (it was c65, which the game leaves at 0: the scale was the water's own
    // height above the map's zero, which happened to suit most maps and broke water near zero, the debug box's);
    // S3.y keeps the depths on the scale the shore's settings were tuned on
    float hgt = abs(S1.x - w.z) * S3.y;
    float h = Depth(uv, w.w, hgt);
    // 0.62.3: only near land. A shallow pool (the ice caves' water Harry wades in) is shallow everywhere and came
    // out see-through with noise across it: the fade now needs the bottom to reach the surface (land) somewhere
    // around the pixel, looked for at eight points
    float r = clamp(S2.w * 10 / w.w, 0.002, 0.1);
    // 0.63.1: land is ground at or a little above the surface; something well in front of it (Harry standing at
    // the edge, a post) is not, and the water around his outline faded in a jagged halo
    float nearLand = LandAt(uv, w, hgt);
    nearLand = max(nearLand, LandAt(uv + float2(r, 0), w, hgt));
    nearLand = max(nearLand, LandAt(uv - float2(r, 0), w, hgt));
    nearLand = max(nearLand, LandAt(uv + float2(0, r), w, hgt));
    nearLand = max(nearLand, LandAt(uv - float2(0, r), w, hgt));
    nearLand = max(nearLand, LandAt(uv + float2(r, r) * 0.7, w, hgt));
    nearLand = max(nearLand, LandAt(uv - float2(r, r) * 0.7, w, hgt));
    nearLand = max(nearLand, LandAt(uv + float2(r, -r) * 0.7, w, hgt));
    nearLand = max(nearLand, LandAt(uv + float2(-r, r) * 0.7, w, hgt));
    float n = tex2D(layer, w.xy * S2.x + S2.yz).g - tex2D(layer, w.xy * (S2.x * 0.37) - S2.yz * 0.6 + 0.31).g;
    float e = lerp(1, saturate((h + n * S1.w) * S1.y), nearLand);
    float foam = e * (1 - e) * 4 * S1.z;
    float3 bg = tex2D(bgTex, uv).rgb * (1 - S3.x * (1 - e));
    return float4(bg + foam * 0.45, saturate(1 - e + foam * 0.35));
}
)";


// 0.63 the mud's edge (water.cpp MudPass): drawn again over each of the game's mud and quicksand surfaces with
// the level geometry's own transforms (world rows c44..c46, view-projection c32..c35, as the game's shader for
// them reads them), blended dst * alpha + rgb: where the ground under the mud is near (its edge, from the scene's
// depth before the mud), the scene as it was is shown back through it, the ground there darker (wet), and the
// mud itself darker towards its rim; the edge wanders with the mud's own texture.
inline const char kMudVS[] = R"(
float4 world[3] : register(c44);
float4 vp[4] : register(c32);
struct VO { float4 p : POSITION; float2 uv : TEXCOORD0; float4 w : TEXCOORD1; };
VO main(float4 p : POSITION, float2 uv : TEXCOORD0) {
    float4 w = float4(dot(p, world[0]), dot(p, world[1]), dot(p, world[2]), 1);
    VO o;
    o.p = float4(dot(w, vp[0]), dot(w, vp[1]), dot(w, vp[2]), dot(w, vp[3]));
    o.uv = uv;
    o.w = float4(w.xyz, o.p.w);
    return o;
}
)";
inline const char kMudPS[] = R"(
sampler2D mudTex : register(s0);
sampler2D depthTex : register(s5);
sampler2D bgTex : register(s6);
float4 S0 : register(c200);  // projection A, B, 1/width, 1/height
float4 M1 : register(c201);  // eye height, 1/band depth, edge noise (units), darkening
float4 HP : register(c204);  // Harry: x, y, z (his feet), 1 (0: no Harry)
float4 EY : register(c205);  // the eye
float Depth(float2 uv, float zw, float hgt) {
    float zs = S0.y / (tex2D(depthTex, uv).r - S0.x);
    return (zs / zw - 1) * hgt;
}
float Land(float h) { return saturate((0.6 - h) / 0.5) * saturate((h + 2.0) / 0.5); }
// (as the shore's: Harry sinking in the mud is not land)
float LandAt(float2 uv, float4 w, float hgt) {
    float k = S0.y / (tex2D(depthTex, uv).r - S0.x) / w.w;
    float3 p = EY.xyz + (w.xyz - EY.xyz) * k;
    float2 dxy = p.xy - HP.xy;
    float his = HP.w * step(HP.z - 0.5, p.z) * step(p.z, HP.z + 6.5) * step(dot(dxy, dxy), 4.0);
    return Land((k - 1) * hgt) * (1 - his);
}
float4 main(float2 uv : TEXCOORD0, float4 w : TEXCOORD1, float2 vp : VPOS) : COLOR {
    float2 suv = (vp + 0.5) * S0.zw;
    float hgt = abs(M1.x - w.z);
    float h = Depth(suv, w.w, hgt);
    float r = clamp(0.4 / w.w, 0.002, 0.1);
    // 0.63.1: land is ground at or a little above the surface; something well in front of it (Harry standing at
    // the edge, a post) is not, and the water around his outline faded in a jagged halo
    float nearLand = LandAt(suv, w, hgt);
    nearLand = max(nearLand, LandAt(suv + float2(r, 0), w, hgt));
    nearLand = max(nearLand, LandAt(suv - float2(r, 0), w, hgt));
    nearLand = max(nearLand, LandAt(suv + float2(0, r), w, hgt));
    nearLand = max(nearLand, LandAt(suv - float2(0, r), w, hgt));
    nearLand = max(nearLand, LandAt(suv + float2(r, r) * 0.7, w, hgt));
    nearLand = max(nearLand, LandAt(suv - float2(r, r) * 0.7, w, hgt));
    nearLand = max(nearLand, LandAt(suv + float2(r, -r) * 0.7, w, hgt));
    nearLand = max(nearLand, LandAt(suv + float2(-r, r) * 0.7, w, hgt));
    float n = tex2D(mudTex, uv * 1.7).g - tex2D(mudTex, uv * 0.53 + 0.31).g;
    // 0.63.1: flat mud only (its normal from the slopes of its world position): the water-mud texture also covers
    // river banks and walls (Native Jungle), and the pass showed what was behind them through them
    float3 nrm = normalize(cross(ddx(w.xyz), ddy(w.xyz)));
    nearLand *= saturate((abs(nrm.z) - 0.85) / 0.1);
    float e = lerp(1, saturate((h + n * M1.z) * M1.y), nearLand);
    float a = 1 - e;                 // how much of the ground shows through
    float rim = nearLand * saturate(1.3 - e);
    float3 bg = tex2D(bgTex, suv).rgb * (1 - M1.w * 0.8 * rim);
    return float4(bg * a, (1 - a) * (1 - M1.w * 0.6 * rim));
}
)";

}  // namespace ssao
