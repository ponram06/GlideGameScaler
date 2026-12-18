#pragma once

// Constant buffer shared by upscaling, sharpening, scenery enhancement, and optical flow passes.
struct alignas(16) ShaderParams
{
    float inW, inH, outW, outH;
    float invInW, invInH, invOutW, invOutH;
    float sharpness;    // 0.0 .. 1.0
    float clarity;      // 0.0 .. 1.0 (scenery vibrance + micro-contrast)
    float flowScale;    // motion vector UV scale / step
    float pad;
};

inline const char *kGlideShaders = R"(
Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
Texture2D tex2 : register(t2);
SamplerState samLinear : register(s0);
SamplerState samPoint  : register(s1);

cbuffer Params : register(b0)
{
    float4 sizeInOut;   // inW, inH, outW, outH
    float4 invInOut;    // 1/inW, 1/inH, 1/outW, 1/outH
    float4 opts;        // sharpness, clarity, flowScale, pad
};

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut vsMain(uint id : SV_VertexID)
{
    VSOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float luma3(float3 c)
{
    return dot(c, float3(0.25, 0.50, 0.25));
}

float3 applyScenery(float3 c, float clarity)
{
    if (clarity <= 0.001)
        return c;
    float l = dot(c, float3(0.2126, 0.7152, 0.0722));
    // Subtle dark-shadow detail lift without washing out midtones/highlights.
    float shadowLift = clarity * 0.024 * pow(saturate(1.0 - l), 3.0);
    c = saturate(c + shadowLift);
    l = dot(c, float3(0.2126, 0.7152, 0.0722));
    float mx = max(c.r, max(c.g, c.b));
    float mn = min(c.r, min(c.g, c.b));
    float sat = mx - mn;
    // Perceptual vibrance: lift muted greens/blues/earth tones while protecting saturated reds/skin.
    float vib = clarity * 0.30 * (1.0 - sat);
    c = saturate(lerp(l.xxx, c, 1.0 + vib));
    // Gentle clip-free S-curve micro-contrast in midtones.
    float3 s = c * c * (3.0 - 2.0 * c);
    return saturate(c + (clarity * 0.14) * (s - c));
}

// Neighborhood-clamped temporal anti-shimmering pass (tex0 = curr, tex1 = prev).
float4 psAntiShimmer(VSOut v) : SV_Target
{
    float2 inv = invInOut.xy;
    float3 c = tex0.SampleLevel(samPoint, v.uv, 0).rgb;
    float3 p = tex1.SampleLevel(samPoint, v.uv, 0).rgb;

    float3 mn = c;
    float3 mx = c;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0) continue;
            float3 n = tex0.SampleLevel(samPoint, v.uv + float2(x, y) * inv, 0).rgb;
            mn = min(mn, n);
            mx = max(mx, n);
        }
    }
    float3 pClamped = clamp(p, mn, mx);
    float diff = abs(luma3(c) - luma3(p));
    float weight = 0.28 * (1.0 - smoothstep(0.03, 0.14, diff));
    return float4(lerp(c, pClamped, weight), 1.0);
}

// Plain bilinear fallback.
float4 psScale(VSOut v) : SV_Target
{
    float3 c = tex0.SampleLevel(samLinear, v.uv, 0).rgb;
    return float4(applyScenery(c, opts.y), 1.0);
}

// Fast 1-pass 5-tap Catmull-Rom bicubic + Contrast Adaptive Sharpening + Scenery Boost.
float3 sampleCatmullRom5(Texture2D tex, float2 uv, float2 texSize, float2 invSize)
{
    float2 samplePos = uv * texSize;
    float2 texPos1 = floor(samplePos - 0.5) + 0.5;
    float2 f = samplePos - texPos1;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    float2 w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 offset12 = w2 / max(w12, 1e-5);
    float2 tc0  = (texPos1 - 1.0) * invSize;
    float2 tc3  = (texPos1 + 2.0) * invSize;
    float2 tc12 = (texPos1 + offset12) * invSize;

    float3 r =
        tex.SampleLevel(samLinear, float2(tc12.x, tc0.y),  0).rgb * (w12.x * w0.y) +
        tex.SampleLevel(samLinear, float2(tc0.x,  tc12.y), 0).rgb * (w0.x  * w12.y) +
        tex.SampleLevel(samLinear, float2(tc12.x, tc12.y), 0).rgb * (w12.x * w12.y) +
        tex.SampleLevel(samLinear, float2(tc3.x,  tc12.y), 0).rgb * (w3.x  * w12.y) +
        tex.SampleLevel(samLinear, float2(tc12.x, tc3.y),  0).rgb * (w12.x * w3.y);
    float norm = (w12.x * w0.y) + (w0.x * w12.y) + (w12.x * w12.y) + (w3.x * w12.y) + (w12.x * w3.y);
    return saturate(r / max(norm, 1e-5));
}

float4 psFastSharp(VSOut v) : SV_Target
{
    float2 inSize = sizeInOut.xy;
    float2 invIn  = invInOut.xy;
    float2 invOut = invInOut.zw;
    float3 c = sampleCatmullRom5(tex0, v.uv, inSize, invIn);
    float3 n = tex0.SampleLevel(samLinear, v.uv + float2(0.0, -invOut.y), 0).rgb;
    float3 s = tex0.SampleLevel(samLinear, v.uv + float2(0.0,  invOut.y), 0).rgb;
    float3 l = tex0.SampleLevel(samLinear, v.uv + float2(-invOut.x, 0.0), 0).rgb;
    float3 r = tex0.SampleLevel(samLinear, v.uv + float2( invOut.x, 0.0), 0).rgb;
    float3 mn = min(c, min(min(n, s), min(l, r)));
    float3 mx = max(c, max(max(n, s), max(l, r)));
    float3 amp = clamp(min(mn, 2.0 - mx) * rcp(max(mx, 1e-5)), 0.0, 1.0);
    float3 w = -sqrt(amp) * lerp(0.0, 0.19, opts.x);
    float3 outC = clamp((c + w * (n + s + l + r)) * rcp(1.0 + 4.0 * w), mn, mx);
    return float4(applyScenery(outC, opts.y), 1.0);
}

// AMD FSR 1.0 EASU (Edge-Adaptive Spatial Upsampling) in HLSL.
void easuSet(inout float2 dir, inout float len, float2 pp, bool biS, bool biT, bool biU, bool biV,
             float lA, float lB, float lC, float lD, float lE)
{
    float w = 0.0;
    if (biS) w = (1.0 - pp.x) * (1.0 - pp.y);
    if (biT) w = pp.x * (1.0 - pp.y);
    if (biU) w = (1.0 - pp.x) * pp.y;
    if (biV) w = pp.x * pp.y;
    float dc = lD - lC;
    float cb = lC - lB;
    float lenX = max(abs(dc), abs(cb));
    lenX = lenX > 1e-5 ? rcp(lenX) : 0.0;
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
    lenX *= lenX;
    len += lenX * w;

    float ec = lE - lC;
    float ca = lC - lA;
    float lenY = max(abs(ec), abs(ca));
    lenY = lenY > 1e-5 ? rcp(lenY) : 0.0;
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
    lenY *= lenY;
    len += lenY * w;
}

void easuTap(inout float3 aC, inout float aW, float2 off, float2 dir, float2 len2, float lob, float clp, float3 c)
{
    float2 v;
    v.x = (off.x * dir.x) + (off.y * dir.y);
    v.y = (off.x * (-dir.y)) + (off.y * dir.x);
    v *= len2;
    float d2 = min(dot(v, v), clp);
    // Polynomial Lanczos2 approximation from FidelityFX FSR 1.0.
    float wB = (2.0 / 5.0) * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = (25.0 / 16.0) * wB - (25.0 / 16.0 - 1.0);
    float w = wB * wA;
    aC += c * w;
    aW += w;
}

float4 psEasu(VSOut v) : SV_Target
{
    float2 inSize = sizeInOut.xy;
    float2 invIn  = invInOut.xy;
    // Map output UV to input texel coordinates centered at top-left texel center.
    float2 pp = v.uv * inSize - 0.5;
    float2 fp = floor(pp);
    pp -= fp;

    // 12-tap FSR1 footprint:
    //     b  c
    //  e  f  g  h
    //  i  j  k  l
    //     n  o
    #define SAMP(ox, oy) tex0.SampleLevel(samPoint, (fp + float2((ox), (oy)) + 0.5) * invIn, 0).rgb
    float3 b = SAMP( 0, -1); float3 c = SAMP( 1, -1);
    float3 e = SAMP(-1,  0); float3 f = SAMP( 0,  0); float3 g = SAMP( 1,  0); float3 h = SAMP( 2,  0);
    float3 i = SAMP(-1,  1); float3 j = SAMP( 0,  1); float3 k = SAMP( 1,  1); float3 l = SAMP( 2,  1);
    float3 n = SAMP( 0,  2); float3 o = SAMP( 1,  2);
    #undef SAMP

    float lB = luma3(b), lC = luma3(c);
    float lE = luma3(e), lF = luma3(f), lG = luma3(g), lH = luma3(h);
    float lI = luma3(i), lJ = luma3(j), lK = luma3(k), lL = luma3(l);
    float lN = luma3(n), lO = luma3(o);

    float2 dir = 0.0;
    float len = 0.0;
    easuSet(dir, len, pp, true,  false, false, false, lB, lE, lF, lG, lJ);
    easuSet(dir, len, pp, false, true,  false, false, lC, lF, lG, lH, lK);
    easuSet(dir, len, pp, false, false, true,  false, lF, lI, lJ, lK, lN);
    easuSet(dir, len, pp, false, false, false, true,  lG, lJ, lK, lL, lO);

    float2 dir2 = dir * dir;
    float dirR = dir2.x + dir2.y;
    bool zro = dirR < (1.0 / 32768.0);
    dirR = rsqrt(max(dirR, 1e-8));
    dir = zro ? float2(1.0, 0.0) : dir * dirR;

    len = len * 0.5;
    len *= len;
    float stretch = (dir.x * dir.x + dir.y * dir.y) * rcp(max(abs(dir.x), abs(dir.y)));
    float2 len2 = float2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = rcp(lob);

    float3 min4 = min(min(f, g), min(j, k));
    float3 max4 = max(max(f, g), max(j, k));

    float3 aC = 0.0;
    float aW = 0.0;
    easuTap(aC, aW, float2( 0.0, -1.0) - pp, dir, len2, lob, clp, b);
    easuTap(aC, aW, float2( 1.0, -1.0) - pp, dir, len2, lob, clp, c);
    easuTap(aC, aW, float2(-1.0,  0.0) - pp, dir, len2, lob, clp, e);
    easuTap(aC, aW, float2( 0.0,  0.0) - pp, dir, len2, lob, clp, f);
    easuTap(aC, aW, float2( 1.0,  0.0) - pp, dir, len2, lob, clp, g);
    easuTap(aC, aW, float2( 2.0,  0.0) - pp, dir, len2, lob, clp, h);
    easuTap(aC, aW, float2(-1.0,  1.0) - pp, dir, len2, lob, clp, i);
    easuTap(aC, aW, float2( 0.0,  1.0) - pp, dir, len2, lob, clp, j);
    easuTap(aC, aW, float2( 1.0,  1.0) - pp, dir, len2, lob, clp, k);
    easuTap(aC, aW, float2( 2.0,  1.0) - pp, dir, len2, lob, clp, l);
    easuTap(aC, aW, float2( 0.0,  2.0) - pp, dir, len2, lob, clp, n);
    easuTap(aC, aW, float2( 1.0,  2.0) - pp, dir, len2, lob, clp, o);

    return float4(clamp(aC * rcp(max(aW, 1e-5)), min4, max4), 1.0);
}

// AMD FSR 1.0 RCAS (Robust Contrast-Adaptive Sharpening) + Scenery Boost.
float4 psRcas(VSOut v) : SV_Target
{
    int2 p = int2(v.uv * sizeInOut.zw);
    int2 maxP = int2(sizeInOut.zw) - 1;
    float3 c  = tex0.Load(int3(clamp(p,               0, maxP), 0)).rgb;
    float3 up = tex0.Load(int3(clamp(p + int2( 0,-1), 0, maxP), 0)).rgb;
    float3 dn = tex0.Load(int3(clamp(p + int2( 0, 1), 0, maxP), 0)).rgb;
    float3 lt = tex0.Load(int3(clamp(p + int2(-1, 0), 0, maxP), 0)).rgb;
    float3 rt = tex0.Load(int3(clamp(p + int2( 1, 0), 0, maxP), 0)).rgb;

    float3 mn = min(c, min(min(up, dn), min(lt, rt)));
    float3 mx = max(c, max(max(up, dn), max(lt, rt)));
    float3 hitMin = min(mn, 2.0 - mx);
    float3 amp = clamp(hitMin * rcp(max(mx, 1e-5)), 0.0, 1.0);
    // RCAS peak sharpening limit ~0.24 prevents ringing.
    float3 w = -sqrt(amp) * lerp(0.0, 0.23, opts.x);
    // Suppress sharpening across extreme noise spikes.
    float lC = luma3(c);
    float nz = 0.25 * (luma3(up) + luma3(dn) + luma3(lt) + luma3(rt)) - lC;
    float maxL = max(lC, max(max(luma3(up), luma3(dn)), max(luma3(lt), luma3(rt))));
    float minL = min(lC, min(min(luma3(up), luma3(dn)), min(luma3(lt), luma3(rt))));
    float nzFactor = saturate(1.0 - 0.5 * abs(nz) * rcp(max(maxL - minL, 1e-4)));
    w *= nzFactor;
    float3 outC = clamp((c + w * (up + dn + lt + rt)) * rcp(1.0 + 4.0 * w), mn, mx);
    return float4(applyScenery(outC, opts.y), 1.0);
}

// Luma downsample (4-tap box filter) for lightweight Optical Flow.
float psLumaDown(VSOut v) : SV_Target
{
    float2 inv = invInOut.xy * 0.5;
    float3 c0 = tex0.SampleLevel(samLinear, v.uv + float2(-inv.x, -inv.y), 0).rgb;
    float3 c1 = tex0.SampleLevel(samLinear, v.uv + float2( inv.x, -inv.y), 0).rgb;
    float3 c2 = tex0.SampleLevel(samLinear, v.uv + float2(-inv.x,  inv.y), 0).rgb;
    float3 c3 = tex0.SampleLevel(samLinear, v.uv + float2( inv.x,  inv.y), 0).rgb;
    return luma3(0.25 * (c0 + c1 + c2 + c3));
}

// Patch SAD helper between prevLuma (tex1) and currLuma (tex0) at coarse/fine resolution.
float patchSad(float2 uv, float2 mv, float2 invRes)
{
    float err = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            float2 d = float2(x, y) * invRes;
            float a = tex1.SampleLevel(samLinear, uv + d, 0).r;
            float b = tex0.SampleLevel(samLinear, uv + d + mv, 0).r;
            err += abs(a - b);
        }
    }
    return err;
}

// Coarse block matching on 1/8-resolution luma (covers +/- 48 source pixels).
float2 psFlowCoarse(VSOut v) : SV_Target
{
    float2 inv = invInOut.xy;
    float2 bestMv = 0.0;
    float bestErr = patchSad(v.uv, 0.0, inv);

    // Step 1: 5x5 stride-2 search (+/-4 coarse texels).
    [loop]
    for (int dy = -4; dy <= 4; dy += 2)
    {
        [loop]
        for (int dx = -4; dx <= 4; dx += 2)
        {
            if (dx == 0 && dy == 0) continue;
            float2 mv = float2(dx, dy) * inv;
            float err = patchSad(v.uv, mv, inv) + 0.0025 * (abs(dx) + abs(dy));
            if (err < bestErr)
            {
                bestErr = err;
                bestMv = mv;
            }
        }
    }
    // Step 2: 3x3 stride-1 refinement around coarse winner.
    float2 center = bestMv;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (dx == 0 && dy == 0) continue;
            float2 mv = center + float2(dx, dy) * inv;
            float err = patchSad(v.uv, mv, inv) + 0.002 * length(mv * sizeInOut.xy);
            if (err < bestErr)
            {
                bestErr = err;
                bestMv = mv;
            }
        }
    }
    return bestMv;
}

// Fine refinement on 1/4-resolution luma + spatial neighbor candidate selection.
float2 psFlowFine(VSOut v) : SV_Target
{
    float2 inv = invInOut.xy;       // 1/4 luma inv size
    float2 invCoarse = invInOut.zw; // 1/8 flow inv size
    // Evaluate center and 4 neighbor coarse vectors to heal block boundaries.
    float2 cand[5];
    cand[0] = tex2.SampleLevel(samPoint, v.uv, 0).xy;
    cand[1] = tex2.SampleLevel(samPoint, v.uv + float2( invCoarse.x, 0.0), 0).xy;
    cand[2] = tex2.SampleLevel(samPoint, v.uv + float2(-invCoarse.x, 0.0), 0).xy;
    cand[3] = tex2.SampleLevel(samPoint, v.uv + float2(0.0,  invCoarse.y), 0).xy;
    cand[4] = tex2.SampleLevel(samPoint, v.uv + float2(0.0, -invCoarse.y), 0).xy;

    float2 bestMv = cand[0];
    float bestErr = patchSad(v.uv, bestMv, inv);
    [unroll]
    for (int i = 1; i < 5; ++i)
    {
        float err = patchSad(v.uv, cand[i], inv);
        if (err < bestErr)
        {
            bestErr = err;
            bestMv = cand[i];
        }
    }
    // Fine +/-1 texel search at 1/4 resolution.
    float2 base = bestMv;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (dx == 0 && dy == 0) continue;
            float2 mv = base + float2(dx, dy) * inv;
            float err = patchSad(v.uv, mv, inv) + 0.0015 * length(mv * sizeInOut.xy);
            if (err < bestErr)
            {
                bestErr = err;
                bestMv = mv;
            }
        }
    }
    return bestMv;
}

// Bidirectional motion-compensated frame synthesis with occlusion rejection + CAS.
// tex0 = currFrame, tex1 = prevFrame, tex2 = fine motion vectors.
float4 psFlowWarp(VSOut v) : SV_Target
{
    float2 mv = tex2.SampleLevel(samLinear, v.uv, 0).xy;
    // Clamp extreme vectors to avoid edge streaks.
    mv = clamp(mv, -0.08, 0.08);
    float2 uvPrev = saturate(v.uv + 0.5 * mv);
    float2 uvCurr = saturate(v.uv - 0.5 * mv);

    float3 cPrev = tex1.SampleLevel(samLinear, uvPrev, 0).rgb;
    float3 cCurr = tex0.SampleLevel(samLinear, uvCurr, 0).rgb;
    float3 cNow  = tex0.SampleLevel(samLinear, v.uv, 0).rgb;

    float mismatch = dot(abs(cPrev - cCurr), float3(0.299, 0.587, 0.114));
    float3 blended = 0.5 * (cPrev + cCurr);
    // When motion match fails (disocclusion / cut / static HUD), favor current frame cleanly.
    float trust = 1.0 - smoothstep(0.08, 0.24, mismatch);
    float3 outC = lerp(cNow, blended, trust);
    return float4(outC, 1.0);
}

// Simple alpha-blended HUD badge shader.
float4 psHud(VSOut v) : SV_Target
{
    return tex0.SampleLevel(samLinear, v.uv, 0);
}
)";
