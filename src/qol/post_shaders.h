// HLSL for the post-processing stage (postfx.cpp), compiled ahead of time by tools/shaders/build.sh
// into post_shaders_bin.h. All passes draw a quad over the 3D window with ssao's kVS (c0 = half-pixel
// offset, c1 = window size / origin as screen fractions), so uv always addresses full-screen textures,
// whatever the size of the target being drawn.
#pragma once

namespace post {

// Bright pass (quarter resolution): a 4x4 box of the scene (four bilinear taps), kept above a
// soft threshold. c0 = full-resolution texel (xy), threshold, knee.
inline const char kBright[] = R"(
sampler2D src : register(s0);
float4 C0 : register(c0);
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float2 t = C0.xy;
    float3 c = (tex2Dlod(src, float4(uv + float2(-t.x, -t.y), 0, 0)).rgb + tex2Dlod(src, float4(uv + float2(t.x, -t.y), 0, 0)).rgb +
                tex2Dlod(src, float4(uv + float2(-t.x, t.y), 0, 0)).rgb + tex2Dlod(src, float4(uv + float2(t.x, t.y), 0, 0)).rgb) * 0.25;
    float l = max(c.r, max(c.g, c.b));
    float k = max(C0.w, 1e-4);
    float soft = clamp(l - C0.z + k, 0, 2 * k);
    soft = soft * soft / (4 * k);
    float w = max(soft, l - C0.z) / max(l, 1e-4);
    return float4(c * w, 1);
}
)";

// Downsample: four bilinear taps one source texel apart (a 4x4 box). c0.xy = source texel.
inline const char kDown[] = R"(
sampler2D src : register(s0);
float4 C0 : register(c0);
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float2 t = C0.xy;
    return (tex2Dlod(src, float4(uv + float2(-t.x, -t.y), 0, 0)) + tex2Dlod(src, float4(uv + float2(t.x, -t.y), 0, 0)) +
            tex2Dlod(src, float4(uv + float2(-t.x, t.y), 0, 0)) + tex2Dlod(src, float4(uv + float2(t.x, t.y), 0, 0))) * 0.25;
}
)";

// Separable 9-tap Gaussian with bilinear taps (5 fetches). c0.xy = direction * texel of the source.
inline const char kBlur[] = R"(
sampler2D src : register(s0);
float4 C0 : register(c0);
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float2 d = C0.xy;
    float4 c = tex2Dlod(src, float4(uv, 0, 0)) * 0.2270270270;
    c += (tex2Dlod(src, float4(uv + d * 1.3846153846, 0, 0)) + tex2Dlod(src, float4(uv - d * 1.3846153846, 0, 0))) * 0.3162162162;
    c += (tex2Dlod(src, float4(uv + d * 3.2307692308, 0, 0)) + tex2Dlod(src, float4(uv - d * 3.2307692308, 0, 0))) * 0.0702702703;
    return c;
}
)";

// Sun shafts, step 1 (quarter resolution): what can shine. Bright, distant pixels near the sun's
// position on screen: the sky and sunlit canopy far away. (Depth alone cannot find the sky: most
// maps draw it as geometry a few dozen units out, and the sky window's own picture is not what
// shows through the canopy.) Without a readable depth buffer, brightness alone decides.
// c0 = full-res texel (xy), cleared-depth threshold, 1 = no depth
// c1 = sun position (screen uv), falloff radius, aspect (w / h)
// c2 = A, B (depth -> distance), distance where pixels start to count, fade length
// c3.y = 1: debug (show the terms: r = far, g = near the sun, b = bright)
inline const char kShaftMask[] = R"(
sampler2D src : register(s0);
sampler2D depthTex : register(s1);
float4 C0 : register(c0);
float4 C1 : register(c1);
float4 C2 : register(c2);
float4 C3 : register(c3);
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float2 o = C0.xy;
    float3 c = (tex2Dlod(src, float4(uv + float2(-o.x, -o.y), 0, 0)).rgb + tex2Dlod(src, float4(uv + float2(o.x, -o.y), 0, 0)).rgb +
                tex2Dlod(src, float4(uv + float2(-o.x, o.y), 0, 0)).rgb + tex2Dlod(src, float4(uv + float2(o.x, o.y), 0, 0)).rgb) * 0.25;
    float l = dot(c, float3(0.299, 0.587, 0.114));
    float d = tex2Dlod(depthTex, float4(uv, 0, 0)).r;
    float far = max(step(C0.z, d), saturate((C2.y / (d + C2.x) - C2.z) / C2.w));
    far = lerp(far, 1, C0.w);
    float bright = smoothstep(0.35, 0.9, l);
    float2 v = (uv - C1.xy) * float2(C1.w, 1);
    float fall = saturate(1 - length(v) / C1.z);
    [branch] if (C3.y > 0.5) return float4(far, fall, bright, 1) * 0.25;
    return float4(c * far * bright * fall * fall, 1);
}
)";

// Sun shafts, step 2: radial blur toward the sun (run twice: coarse, then fine; 16 x 16 taps).
// c0 = sun position (screen uv), step scale (fraction of the way to the sun), decay per tap.
// c1.x = weight per tap.
inline const char kShaftBlur[] = R"(
sampler2D src : register(s0);
float4 C0 : register(c0);
float4 C1 : register(c1);
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float2 delta = (uv - C0.xy) * (C0.z / 16.0);
    float2 p = uv;
    float illum = 1;
    float3 sum = 0;
    [unroll] for (int i = 0; i < 16; ++i) {
        sum += tex2Dlod(src, float4(p, 0, 0)).rgb * illum;
        illum *= C0.w;
        p -= delta;
    }
    return float4(sum * C1.x, 1);
}
)";

// Depth-of-field focus (1x1 target, alpha-blended over last frame's value so the focus glides):
// the nearest surface in a 5x5 grid over the middle of the window (cutscenes frame their subject
// there), ignoring anything closer than c0.z (a leaf brushing the camera). c0 = A, B, min distance,
// blend (1 on the first cutscene frame); c1 = window centre (uv), half extent of the grid (uv).
inline const char kFocus[] = R"(
sampler2D depthTex : register(s0);
float4 P0 : register(c0);
float4 P1 : register(c1);
float Dist(float2 uv) { return P0.y / (tex2Dlod(depthTex, float4(uv, 0, 0)).r + P0.x); }
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float best = 1e5;
    for (int j = 0; j < 5; j++)
        for (int i = 0; i < 5; i++) {
            float2 o = float2(i - 2, j - 2) * 0.5;
            float d = Dist(P1.xy + o * P1.zw);
            // centre-weighted: corners of the grid count as a little farther
            d *= 1 + 0.15 * dot(o, o);
            if (d > P0.z) best = min(best, d);
        }
    return float4(best, best, best, P0.w);
}
)";

// Final pass (full resolution, written over the 3D window of the back buffer): sharpening,
// depth of field, bloom, sun shafts, colour grading, vignette.
//   s0 scene  s1 bloom (1/4)  s2 wide bloom (1/8)  s3 shafts (1/4)  s4 blurred scene (1/4)  s5 depth
//   s6 DOF focus distance (1x1)
//   c0 = texel (xy), sharpening (0 = off)                c1 = bloom, wide bloom weight, shafts, DOF mix
//   c2 = shaft colour (rgb), vignette                    c3 = exposure (multiplier), contrast, saturation
//   c4 = lift (rgb)   c5 = 1 / gamma (rgb)   c6 = gain x white balance (rgb)
//   c7 = A, B (depth -> distance), DOF focus range (fraction of the focus distance), near plane
//   c8 = window origin (uv), 1 / window size (uv)        c9 = window centre (uv), debug view (1 shafts, 2 bloom)
inline const char kFinal[] = R"(
sampler2D src : register(s0);
sampler2D bloomQ : register(s1);
sampler2D bloomE : register(s2);
sampler2D shafts : register(s3);
sampler2D dofTex : register(s4);
sampler2D depthTex : register(s5);
sampler2D focusTex : register(s6);
float4 C0 : register(c0);
float4 C1 : register(c1);
float4 C2 : register(c2);
float4 C3 : register(c3);
float4 C4 : register(c4);
float4 C5 : register(c5);
float4 C6 : register(c6);
float4 C7 : register(c7);
float4 C8 : register(c8);
float4 C9 : register(c9);
float3 S(float2 uv) { return tex2Dlod(src, float4(uv, 0, 0)).rgb; }
float Dist(float2 uv) { return C7.y / (tex2Dlod(depthTex, float4(uv, 0, 0)).r + C7.x); }
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float3 c = S(uv);
    [branch] if (C0.z > 0) {
        // contrast-adaptive sharpening (after AMD's CAS): stronger where the neighbourhood is flat
        float2 t = C0.xy;
        float3 n = S(uv + float2(0, -t.y)), s = S(uv + float2(0, t.y)), w = S(uv + float2(-t.x, 0)), e = S(uv + float2(t.x, 0));
        float3 mn = min(c, min(min(n, s), min(w, e))), mx = max(c, max(max(n, s), max(w, e)));
        float3 amp = sqrt(saturate(min(mn, 1 - mx) / max(mx, 1e-4)));
        float3 wt = -amp * lerp(0.125, 0.2, C0.z);
        c = saturate((c + (n + s + w + e) * wt) / (1 + 4 * wt));
    }
    [branch] if (C1.w > 0) {
        // depth of field (cutscenes): the focus (kFocus) is the nearest subject in the middle of the
        // picture. Everything within the in-focus band around it stays sharp; behind it the blur
        // ramps in over twice that band; in front only clearly nearer things soften, and less.
        float f = tex2Dlod(focusTex, float4(0.5, 0.5, 0, 0)).r;
        float d = Dist(uv);
        float band = max(C7.z * f, 1.0);
        float behind = saturate((d - f - band) / (2 * band));
        float front = saturate((f - 0.5 * band - d) / band) * 0.5;
        float coc = max(behind, front);
        c = lerp(c, tex2Dlod(dofTex, float4(uv, 0, 0)).rgb, coc * C1.w);
    }
    float3 bloom = (tex2Dlod(bloomQ, float4(uv, 0, 0)).rgb + tex2Dlod(bloomE, float4(uv, 0, 0)).rgb * C1.y) * C1.x;
    float3 shaft = tex2Dlod(shafts, float4(uv, 0, 0)).rgb * C2.rgb * C1.z;
    [branch] if (C9.z > 0) return float4(C9.z < 1.5 ? shaft * 4 : bloom * 2, 1);
    c += bloom + shaft;
    // grading: exposure, contrast around mid-grey, saturation, then lift / gamma / gain
    c *= C3.x;
    c = (c - 0.45) * C3.y + 0.45;
    float l = dot(c, float3(0.299, 0.587, 0.114));
    c = lerp(l.xxx, c, C3.z);
    c = pow(saturate(C6.rgb * (c + C4.rgb * (1 - c))), C5.rgb);
    float2 wv = (uv - C8.xy) * C8.zw - 0.5;
    float v = dot(wv, wv) * 2;
    c *= 1 - C2.w * v;
    return float4(saturate(c), 1);
}
)";

// ---- SMAA 1x (Jorge Jimenez et al., MIT licence, third_party/smaa): SMAA.hlsl is put in front of
// each of these by the shader build. Vertex shaders take the same quad and constants as kVS, plus
// c2 = (1/w, 1/h, w, h); pixel shaders get that in c0.
#define PTLE_SMAA_VS_HEAD                                                                      \
    "#define SMAA_HLSL_3 1\n#define SMAA_PRESET_HIGH 1\n#define SMAA_INCLUDE_PS 0\n"             \
    "float4 hp : register(c0);\nfloat4 win : register(c1);\nfloat4 rtm : register(c2);\n"        \
    "#define SMAA_RT_METRICS rtm\n"
#define PTLE_SMAA_PS_HEAD                                                                      \
    "#define SMAA_HLSL_3 1\n#define SMAA_PRESET_HIGH 1\n#define SMAA_INCLUDE_VS 0\n"             \
    "float4 rtm : register(c0);\n#define SMAA_RT_METRICS rtm\n"

inline const char kSmaaHeadVS[] = PTLE_SMAA_VS_HEAD;
inline const char kSmaaHeadPS[] = PTLE_SMAA_PS_HEAD;

inline const char kSmaaEdgeVS[] = R"(
struct VO { float4 p : POSITION; float2 uv : TEXCOORD0; float4 o0 : TEXCOORD1; float4 o1 : TEXCOORD2; float4 o2 : TEXCOORD3; };
VO main(float2 p : POSITION) {
    VO o;
    o.p = float4(p + hp.xy, 0, 1);
    o.uv = (p * float2(0.5, -0.5) + 0.5) * win.xy + win.zw;
    float4 off[3];
    SMAAEdgeDetectionVS(o.uv, off);
    o.o0 = off[0]; o.o1 = off[1]; o.o2 = off[2];
    return o;
}
)";
inline const char kSmaaEdgePS[] = R"(
sampler2D colorTex : register(s0);
float4 main(float2 uv : TEXCOORD0, float4 o0 : TEXCOORD1, float4 o1 : TEXCOORD2, float4 o2 : TEXCOORD3) : COLOR0 {
    float4 off[3] = {o0, o1, o2};
    return float4(SMAALumaEdgeDetectionPS(uv, off, colorTex), 0, 0);
}
)";
inline const char kSmaaWeightVS[] = R"(
struct VO { float4 p : POSITION; float2 uv : TEXCOORD0; float2 pix : TEXCOORD1; float4 o0 : TEXCOORD2; float4 o1 : TEXCOORD3; float4 o2 : TEXCOORD4; };
VO main(float2 p : POSITION) {
    VO o;
    o.p = float4(p + hp.xy, 0, 1);
    o.uv = (p * float2(0.5, -0.5) + 0.5) * win.xy + win.zw;
    float4 off[3];
    SMAABlendingWeightCalculationVS(o.uv, o.pix, off);
    o.o0 = off[0]; o.o1 = off[1]; o.o2 = off[2];
    return o;
}
)";
inline const char kSmaaWeightPS[] = R"(
sampler2D edgesTex : register(s0);
sampler2D areaTex : register(s1);
sampler2D searchTex : register(s2);
float4 main(float2 uv : TEXCOORD0, float2 pix : TEXCOORD1, float4 o0 : TEXCOORD2, float4 o1 : TEXCOORD3, float4 o2 : TEXCOORD4) : COLOR0 {
    float4 off[3] = {o0, o1, o2};
    return SMAABlendingWeightCalculationPS(uv, pix, off, edgesTex, areaTex, searchTex, float4(0, 0, 0, 0));
}
)";
inline const char kSmaaBlendVS[] = R"(
struct VO { float4 p : POSITION; float2 uv : TEXCOORD0; float4 o0 : TEXCOORD1; };
VO main(float2 p : POSITION) {
    VO o;
    o.p = float4(p + hp.xy, 0, 1);
    o.uv = (p * float2(0.5, -0.5) + 0.5) * win.xy + win.zw;
    SMAANeighborhoodBlendingVS(o.uv, o.o0);
    return o;
}
)";
inline const char kSmaaBlendPS[] = R"(
sampler2D colorTex : register(s0);
sampler2D blendTex : register(s1);
float4 main(float2 uv : TEXCOORD0, float4 o0 : TEXCOORD1) : COLOR0 {
    return SMAANeighborhoodBlendingPS(uv, o0, colorTex, blendTex);
}
)";

}  // namespace post
