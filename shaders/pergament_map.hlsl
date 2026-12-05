// Pergament minimap disc: one quad per frame (docs/pergament-rework.md, sections 8.4 and 8.5).
// Parchment map, contour lines, explored/unexplored smoke, blue/purple shroud clouds,
// vignette, view cone, drop shadow and bronze rim. Output is premultiplied alpha
// (blend ONE, ONE_MINUS_SRC_ALPHA). All colour math is in 0..255 gamma space like the
// CPU reference (mockups/pergament/src/render.cs); the noise is bit-compatible with it.
//
// Build: tools/build_shaders.ps1 (DXC -spirv, vs_6_0/ps_6_0, entry vsmain/psmain -> "main").

struct MapPush                 // 80 bytes, std430 float4 rows
{
    float4 disc;               // centerX, centerY (framebuffer px), radiusPx, uiScale
    float4 target;             // 2/width, 2/height, timeSeconds, asfloat(flags)
    float4 view;               // playerX, playerZ, unitsPerPixel, headingRad
    float4 heightInfo;         // heightMin, heightMax - heightMin, contourStep, contoursEnabled
    float4 options;            // shroudEnabled, srgbTarget (HDR10: white nits), flameLevel (info), reserved
};
[[vk::push_constant]] MapPush pc;

[[vk::combinedImageSampler]][[vk::binding(0, 0)]] Texture2D<float4> mapTex;
[[vk::combinedImageSampler]][[vk::binding(0, 0)]] SamplerState mapSmp;
[[vk::combinedImageSampler]][[vk::binding(1, 0)]] Texture2D<float4> fogTex;     // R8: 0 unexplored .. 1 explored
[[vk::combinedImageSampler]][[vk::binding(1, 0)]] SamplerState fogSmp;
[[vk::combinedImageSampler]][[vk::binding(2, 0)]] Texture2D<float4> shroudTex;  // RG8: normal, deadly density
[[vk::combinedImageSampler]][[vk::binding(2, 0)]] SamplerState shroudSmp;
[[vk::combinedImageSampler]][[vk::binding(3, 0)]] Texture2D<float4> heightTex;  // R32F: (h - min) / range, fetched (no filtering)
[[vk::combinedImageSampler]][[vk::binding(3, 0)]] SamplerState heightSmp;

static const uint FrameAnimate = 1u;
static const uint FrameRevealAll = 2u;
static const uint FrameIgnoreFogForShroud = 4u;
static const float kWorld = 10240.0;

struct VsOut
{
    float4 pos : SV_Position;
};

VsOut vsmain(uint id : SV_VertexID)
{
    // two triangles: (0,0) (1,0) (1,1) (0,0) (1,1) (0,1)
    float2 q = float2((id == 1 || id == 2 || id == 4) ? 1.0 : 0.0,
                      (id == 2 || id == 4 || id == 5) ? 1.0 : 0.0);
    float ext = pc.disc.z + 12.0 * pc.disc.w;            // radius + room for rim and drop shadow
    float2 p = pc.disc.xy + (q * 2.0 - 1.0) * ext;
    VsOut o;
    o.pos = float4(p * pc.target.xy - 1.0, 0.0, 1.0);
    return o;
}

// ---- noise, identical to render.cs (wrapping int math, 24-bit hash) ----
float Hash(int x, int y)
{
    uint h = (uint)(x * 374761393 + y * 668265263);
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return (float)(h & 0xFFFFFFu) / 16777215.0;
}

float VNoise(float2 p)
{
    float2 fl = floor(p);
    int2 i = int2(fl);
    float2 f = p - fl;
    f = f * f * (3.0 - 2.0 * f);
    float a = Hash(i.x, i.y), b = Hash(i.x + 1, i.y), c = Hash(i.x, i.y + 1), d = Hash(i.x + 1, i.y + 1);
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float Fbm(float2 p, int oct)
{
    float s = 0.0, a = 0.5, n = 0.0;
    [unroll(5)] for (int k = 0; k < oct; ++k)
    {
        s += a * VNoise(p);
        n += a;
        p = p * 2.03 + float2(17.1, 9.7);
        a *= 0.5;
    }
    return s / n;
}

float Sat(float x) { return saturate(x); }
float Smooth(float a, float b, float x) { return smoothstep(a, b, x); }           // a < b
float SmoothDown(float a, float b, float x) { return 1.0 - smoothstep(b, a, x); } // render.cs Smooth(a, b, x) with a > b

float2 WorldToUv(float2 w) { return float2(w.x / kWorld, 1.0 - w.y / kWorld); }

// fp32 bilinear with clamp-to-edge, identical to render.cs BilF. Hardware filtering would
// quantise the height and break contours into speckles on flat ground.
float HeightBilinear(float2 uv)
{
    uint w, h;
    heightTex.GetDimensions(w, h);
    const float2 f = uv * float2(w, h) - 0.5;
    const float2 f0 = floor(f);
    const float2 t = f - f0;
    const int2 maxIndex = int2(w, h) - 1;
    const int2 a = clamp(int2(f0), int2(0, 0), maxIndex);
    const int2 b = clamp(int2(f0) + 1, int2(0, 0), maxIndex);
    const float h00 = heightTex.Load(int3(a.x, a.y, 0)).r, h10 = heightTex.Load(int3(b.x, a.y, 0)).r;
    const float h01 = heightTex.Load(int3(a.x, b.y, 0)).r, h11 = heightTex.Load(int3(b.x, b.y, 0)).r;
    return lerp(lerp(h00, h10, t.x), lerp(h01, h11, t.x), t.y);
}

float3 Cloud(float3 col, float dens, float mott, float speck, float efs, float3 cd, float3 cl, float3 tint, float a0)
{
    if (dens <= 0.001) return col;
    float e = Smooth(0.12, 0.80, dens + (mott - 0.5) * 0.35) * efs;
    if (e <= 0.0) return col;
    float k = Smooth(0.30, 0.75, mott * 0.75 + speck * 0.25);
    col *= lerp(float3(1.0, 1.0, 1.0), tint, e);
    return lerp(col, lerp(cd, cl, k), e * (a0 + 0.34 * k));
}

float3 SrgbToLinear(float3 c)
{
    return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4));
}

float4 psmain(VsOut i) : SV_Target
{
    const uint flags = asuint(pc.target.w);
    const float u = pc.disc.w;
    const float R = pc.disc.z;
    const float2 s = i.pos.xy - pc.disc.xy;                // pixel centre offset, y down
    const float r = length(s);
    if (r > R + 10.0 * u)
        discard;

    // screen -> world (exact inverse of WorldToScreenOffset)
    const float ch = cos(pc.view.w), sh = sin(pc.view.w);
    const float2 nu = float2(ch * s.x - sh * s.y, sh * s.x + ch * s.y);
    const float2 w = float2(pc.view.x + nu.x * pc.view.z, pc.view.y - nu.y * pc.view.z);
    const float2 uv = WorldToUv(w);

    // contour derivative is taken in uniform control flow (before any branch)
    const float hn = (HeightBilinear(uv) * pc.heightInfo.y + pc.heightInfo.x) / pc.heightInfo.z;
    const float fw = fwidth(hn) + 1e-6;

    const float rimW = 3.4 * u;
    float4 P = float4(0.0, 0.0, 0.0, 0.50 * (1.0 - smoothstep(R + rimW - 1.0 * u, R + rimW + 6.0 * u, r)));

    const float mA = Sat(R - r + 0.5);
    if (mA > 0.0)
    {
        // 1. parchment
        const float3 m = mapTex.SampleLevel(mapSmp, uv, 0).rgb;
        const float L = dot(m, float3(0.299, 0.587, 0.114));
        float t = Sat((L - 0.10) / 0.36);
        t = t * t * (3.0 - 2.0 * t) * 0.6 + t * 0.4;
        const float3 pDark = float3(80, 75, 63), pMid = float3(128, 120, 101), pLight = float3(168, 159, 135);
        float3 col = t < 0.5 ? lerp(pDark, pMid, t * 2.0) : lerp(pMid, pLight, (t - 0.5) * 2.0);
        col *= 0.92 + 0.16 * Fbm(w * 0.0045, 4) + 0.05 * (Fbm(w * 0.11, 2) - 0.5);

        // 2. contours
        if (pc.heightInfo.w > 0.5)
        {
            const float d = 0.5 - abs(frac(hn) - 0.5);
            const float ink = 1.0 - Smooth(0.5, 1.4, d / fw);
            const float fade = 1.0 - Smooth(0.22, 0.45, fw * u);
            col = lerp(col, float3(66, 58, 46), 0.22 * ink * fade);
        }

        // 3. domain warp for fog and shroud edges (world anchored)
        const float2 warp = float2(Fbm(w * 0.011 + float2(5.2, 1.3), 3) - 0.5, Fbm(w * 0.011 + float2(-8.4, 6.6), 3) - 0.5) * 70.0;
        const float2 uvw = WorldToUv(w + warp);
        const float2 drift = (flags & FrameAnimate) != 0 ? pc.target.z * float2(0.9, 0.5) : float2(0.0, 0.0);
        const float2 wd = w + drift;                       // drifting detail (mott, speck, n3) only

        // 4. explored mask
        const float f = fogTex.SampleLevel(fogSmp, uvw, 0).r;
        float fb = 0.0;
        {
            const float wt[5] = { 1.0, 2.0, 3.0, 2.0, 1.0 };
            [unroll] for (int y = 0; y < 5; ++y)
                [unroll] for (int x = 0; x < 5; ++x)
                    fb += wt[x] * wt[y] * fogTex.SampleLevel(fogSmp, uv + float2(x - 2, y - 2) * (4.0 / 1280.0), 0).r;
            fb /= 81.0;
        }
        const float nf = Fbm(w * 0.0085 + float2(3.1, -7.3), 4);
        const float n2 = Fbm(w * 0.010 + float2(31.0, -12.0), 5);
        float ef = Smooth(0.40, 0.58, f + (n2 - 0.5) * 0.50);
        if ((flags & FrameRevealAll) != 0)
            ef = 1.0;

        // 5. shroud clouds (only where explored, unless the deadly demo ignores fog)
        if (pc.options.x > 0.5)
        {
            const float2 dens = shroudTex.SampleLevel(shroudSmp, uvw, 0).rg;
            if (dens.x > 0.001 || dens.y > 0.001)
            {
                const float mott = Fbm(wd * 0.016 + float2(-4.0, 9.0), 4);
                const float speck = Fbm(wd * 0.05 + float2(2.0, -3.0), 2);
                const float efs = (flags & FrameIgnoreFogForShroud) != 0 ? 1.0 : ef;
                col = Cloud(col, dens.x, mott, speck, efs, float3(60, 105, 168), float3(152, 193, 232), float3(0.84, 0.93, 1.08), 0.20);
                col = Cloud(col, dens.y, mott, speck, efs, float3(98, 56, 142), float3(182, 140, 214), float3(0.97, 0.84, 1.06), 0.26);
            }
        }

        if ((flags & FrameIgnoreFogForShroud) == 0)
        {
            // 6. smoke shadow just inside the explored edge
            col *= 1.0 - 0.40 * ef * (1.0 - Smooth(0.15, 0.95, fb + (nf - 0.5) * 0.35));

            // 7. unexplored smoke
            const float un = 1.0 - ef;
            if (un > 0.0005)
            {
                const float n2b = Fbm((w + 16.0) * 0.010 + float2(31.0, -12.0), 5);
                const float n3 = Fbm(wd * 0.035 + float2(-9.0, 2.0), 3);
                const float lit = Sat(0.5 + (n2 - n2b) * 7.0);
                const float k = Smooth(0.30, 0.80, n2) * 0.7 + 0.3 * n3;
                const float edge = Smooth(0.0, 0.3, un) * (1.0 - Smooth(0.3, 0.85, un));
                const float3 sm = lerp(float3(30, 29, 29), float3(70, 68, 64), k) * (0.82 + 0.36 * lit) + 10.0 * edge;
                col = lerp(col, sm, Sat(un * 1.02));
            }
        }

        // 8. vignette, inner rim shade, view cone
        const float vig = 1.0 - 0.20 * pow(Smooth(0.55, 1.0, r / R), 1.5);
        const float inner = 1.0 - 0.40 * exp(-(R - r) / (2.6 * u));
        col *= vig * inner;
        const float ang = atan2(s.x, -s.y);
        const float cone = SmoothDown(0.60, 0.38, abs(ang)) * (1.0 - Smooth(8.0 * u, 70.0 * u, r)) * Smooth(3.0 * u, 9.0 * u, r);
        col += (255.0 - col) * 0.08 * cone;

        // 9a. map over drop shadow (premultiplied)
        P.rgb = col / 255.0 * mA + P.rgb * (1.0 - mA);
        P.a = mA + P.a * (1.0 - mA);
    }

    // 9b. bronze rim
    const float bandA = Sat(r - R + 0.5) * Sat(R + rimW - r + 0.5);
    if (bandA > 0.0)
    {
        const float tt = Sat((r - R) / rimW);
        const float2 nrm = s / max(r, 1e-3);
        const float lit = 0.80 + 0.38 * (-dot(nrm, float2(-0.55, -0.83)));
        const float prof = exp(-pow((tt - 0.42) / 0.22, 2.0));
        float3 bronze = lerp(float3(52, 39, 27), float3(176, 138, 86), prof);
        if (tt < 0.15)
            bronze *= 0.75;
        bronze = min(255.0, bronze * lit);
        P.rgb = bronze / 255.0 * bandA + P.rgb * (1.0 - bandA);
        P.a = bandA + P.a * (1.0 - bandA);
    }

#if OUTPUT_PQ
    return OutputHdr10(P, pc.options.y);                     // hdr10_output.hlsl
#else
    if (pc.options.y > 0.5 && P.a > 0.0)
        P.rgb = SrgbToLinear(saturate(P.rgb / P.a)) * P.a;   // sRGB swapchain: hardware re-encodes
    return P;
#endif
}
