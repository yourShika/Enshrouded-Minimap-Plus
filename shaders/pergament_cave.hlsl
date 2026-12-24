// Pergament cave view (docs/cave-map.md, section 3): replaces the map quad while the cave view
// is shown. Dark rock, the recorded trail as light parchment paths (current floor) and faint
// paths (other floors), an optional underlay (Option B, channel B) and the live tail from the
// last trail point to the player. Vignette, inner rim, view cone, drop shadow and bronze rim
// are the map shader's, so the disc looks the same. Premultiplied alpha output, colour math in
// 0..255 gamma space like pergament_map.hlsl.
//
// The vertex stage is pergament_map.hlsl's vsmain (the same SPIR-V): its 80-byte push block is
// a prefix of CavePush and it reads only disc and target.
// Build: tools/build_shaders.ps1 (DXC -spirv, ps_6_0, entry psmain -> "main").
//
// CAVE_LEVELS=1 (modules of their own) draws all levels at once (cave_levels=all): the texture then
// holds two layers of size x size texels on top of each other, each with R trail cover, G class (255
// floor, 96 wall), B height of the floor or wall, A height of the trail (128 + 0.5 m steps to the
// raster's reference height, 0 none). Every height becomes a brightness by its distance to the
// player: the current level is bright, the others are darker, and climbing fades between them.
// src/rework/cave_levels.cpp has the same LevelWeight, tests/cave_shade.h this drawing on the CPU.

struct CavePush                // 96 bytes; the first 48 bytes are MapPush's disc/target/view
{
    float4 disc;               // centerX, centerY, radiusPx, uiScale
    float4 target;             // 2/width, 2/height, timeSeconds, asfloat(flags)
    float4 view;               // playerX, playerZ, unitsPerPixel, headingRad
    float4 cave;               // westX, northZ, 1/(size*texelMetres), texelMetres
    float4 tail;               // tailX, tailZ, tailOn, pathHalfWidthM (1.5)
    float4 options;            // output (0 sdr, 1 srgb target, HDR: white nits), underlayOn,
                               // CAVE_LEVELS: player height - reference height (m), reserved
};
[[vk::push_constant]] CavePush pc;

[[vk::combinedImageSampler]][[vk::binding(0, 0)]] Texture2D<float4> caveTex;  // R cur, G other, B underlay
[[vk::combinedImageSampler]][[vk::binding(0, 0)]] SamplerState caveSmp;

struct VsOut
{
    float4 pos : SV_Position;
};

// ---- noise, identical to pergament_map.hlsl ----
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

float3 SrgbToLinear(float3 c)
{
    return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4));
}

// Distance in metres from p to the segment a -> b.
float SegmentDistance(float2 p, float2 a, float2 b)
{
    const float2 ab = b - a;
    const float len2 = dot(ab, ab);
    const float t = len2 > 1e-6 ? saturate(dot(p - a, ab) / len2) : 0.0;
    return length(p - (a + ab * t));
}

#if CAVE_LEVELS
float LevelWeight(float distance)
{
    const float d = abs(distance);
    const float dim = 0.25 + 0.20 * exp(-max(d - 2.5, 0.0) / 12.0);
    return dim + (1.0 - dim) * (1.0 - smoothstep(2.5, 6.0, d));
}

float HeightWeight(float code) { return LevelWeight((round(code * 255.0) - 128.0) * 0.5 - pc.options.z); }
#endif

float4 psmain(VsOut i) : SV_Target
{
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

    const float rimW = 3.4 * u;
    float4 P = float4(0.0, 0.0, 0.0, 0.50 * (1.0 - smoothstep(R + rimW - 1.0 * u, R + rimW + 6.0 * u, r)));

    const float mA = Sat(R - r + 0.5);
    if (mA > 0.0)
    {
        // 1. rock
        float3 col = lerp(float3(20, 18, 16), float3(38, 34, 30), Fbm(w * 0.06, 3)) * (0.92 + 0.16 * Fbm(w * 0.012, 3));

        // 2. the raster: texel (col, row) = cell (westX + col, northZ - 1 - row), 1 m cells
        const float2 uv = float2(w.x - pc.cave.x, pc.cave.y - w.y) * pc.cave.z;

#if CAVE_LEVELS
        // 3. The four texels around the pixel. Heights must not be filtered, so every texel is turned
        //    into its brightness first; of its two levels the brighter one counts.
        const int size = (int)round(1.0 / (pc.cave.z * pc.cave.w));
        const float2 tc = uv * (float)size - 0.5;
        const float2 f = frac(tc);
        float2 floorC = float2(0.0, 0.0), wallC = float2(0.0, 0.0);   // cover, cover * brightness
        float2 trailC[2] = { float2(0.0, 0.0), float2(0.0, 0.0) };
        [unroll] for (int n = 0; n < 4; ++n)
        {
            const int2 o = int2(n & 1, n >> 1);
            const int2 q = int2(floor(tc)) + o;
            if (any(q < 0) || any(q >= size))
                continue;
            const float share = (o.x != 0 ? f.x : 1.0 - f.x) * (o.y != 0 ? f.y : 1.0 - f.y);
            float floorW = 0.0, wallW = 0.0;
            [unroll] for (int k = 0; k < 2; ++k)
            {
                const float4 t = caveTex.Load(int3(q.x, q.y + k * size, 0));
                if (t.g > 0.6)
                    floorW = max(floorW, HeightWeight(t.b));
                else if (t.g > 0.25)
                    wallW = max(wallW, HeightWeight(t.b));
                trailC[k] += share * t.r * float2(1.0, HeightWeight(t.a));
            }
            if (floorW > 0.0)
                floorC += share * float2(1.0, floorW);
            else if (wallW > 0.0)
                wallC += share * float2(1.0, wallW);
        }
        const float floorA = Smooth(0.35, 0.65, floorC.x);
        const float wallA = Smooth(0.30, 0.60, wallC.x) * (1.0 - floorA);
        col = lerp(col, float3(12, 10, 8), 0.85 * wallA * wallC.y / max(wallC.x, 1e-4));
        const float grain = 0.94 + 0.10 * Fbm(w * 0.35, 2);
        col = lerp(col, float3(148, 133, 105) * grain, 0.85 * floorA * floorC.y / max(floorC.x, 1e-4));

        // 4. and 5. the trails, the darker level first; the live tail belongs to the bright one
        const float tailCov = pc.tail.z > 0.5 ?
            1.0 - Smooth(pc.tail.w - 0.4, pc.tail.w + 0.4, SegmentDistance(w, pc.tail.xy, pc.view.xy)) : 0.0;
        const bool swapped = trailC[0].y > trailC[1].y;
        [unroll] for (int m = 0; m < 2; ++m)
        {
            float2 c = trailC[(m == 0) == swapped ? 1 : 0];
            if (m == 1)
                c = max(c, tailCov);
            const float weight = c.y / max(c.x, 1e-4);
            const float path = Smooth(0.42, 0.58, c.x);
            const float rim = saturate(Smooth(0.25, 0.42, c.x) - path);
            col = lerp(col, float3(66, 58, 46), 0.6 * rim * weight);
            col = lerp(col, float3(206, 192, 158) * grain, path * weight);
        }
#else
        float4 t = float4(0.0, 0.0, 0.0, 0.0);
        if (all(uv >= 0.0) && all(uv <= 1.0))
            t = caveTex.SampleLevel(caveSmp, uv, 0);

        // 3. underlay (Option B: the floor plan, B = 255 floor, 96 wall, 40 the passage goes on
        //    above or below the floor band (a ramp or stair), 0 rock or unknown), then the other
        //    floors under the current one. The four texels around the pixel are classified first
        //    and then interpolated (GatherBlue), so the step from floor to 0 or to 40 never passes
        //    through the wall value: only walls get the dark ink line. The plan floor is a dim
        //    parchment (lighter than rock, darker than a walked path); where the passage leaves the
        //    band it fades out (fainter parchment, no ink) instead of ending like a wall; other
        //    floors on the plan are drawn as darker ink so they stay visible on it. Without an
        //    underlay floorA stays 0 and this step is the plain trail drawing.
        float floorA = 0.0;
        if (pc.options.y > 0.5)
        {
            float4 b4 = float4(0.0, 0.0, 0.0, 0.0);
            float2 f = float2(0.0, 0.0);
            if (all(uv >= 0.0) && all(uv <= 1.0))
            {
                // The 2x2 texels and their weights from one float position: base is the texel up
                // and left of the pixel (tc = uv * size - 0.5), f the bilinear weights, and the
                // gather is taken at the corner shared by the four texel centres, (base + 1) / size.
                // Gathering at the raw uv lets the GPU pick the four texels with its own fixed-point
                // rounding: near a texel centre that is another 2x2 set than floor(tc), and the pixel
                // gets the class of a neighbouring texel (isolated dots along every plan edge).
                const float size = 1.0 / (pc.cave.z * pc.cave.w);
                const float2 tc = uv * size - 0.5;
                const float2 base = floor(tc);
                f = tc - base;
                b4 = caveTex.GatherBlue(caveSmp, (base + 1.0) / size); // w (x0,y0), z (x1,y0), x (x0,y1), y (x1,y1)
            }
            const float4 wgt = float4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));
            const float4 isFloor = step(0.6, b4);
            const float4 isWall = step(0.25, b4) - isFloor;
            const float4 isCont = step(0.08, b4) - step(0.25, b4);
            floorA = Smooth(0.35, 0.65, dot(wgt, isFloor));
            const float wallA = Smooth(0.30, 0.60, dot(wgt, isWall)) * (1.0 - floorA);
            const float contA = Smooth(0.25, 0.75, dot(wgt, isCont)) * (1.0 - floorA);
            col = lerp(col, float3(12, 10, 8), 0.85 * wallA);
            const float3 plan = float3(118, 106, 84) * (0.94 + 0.10 * Fbm(w * 0.35, 2));
            col = lerp(col, plan, 0.80 * floorA + 0.40 * contA);
            col = lerp(col, float3(70, 60, 46), 0.50 * Smooth(0.45, 0.6, t.g) * floorA);
        }
        col = lerp(col, float3(112, 102, 84), 0.45 * Smooth(0.45, 0.6, t.g) * (1.0 - floorA));

        // 4. live tail: the last trail point -> the player
        float tailCov = 0.0;
        if (pc.tail.z > 0.5)
        {
            const float halfW = pc.tail.w;
            const float d = SegmentDistance(w, pc.tail.xy, pc.view.xy);
            tailCov = 1.0 - Smooth(halfW - 0.4, halfW + 0.4, d);
        }

        // 5. current floor: parchment path with a thin ink edge
        const float cur = max(Smooth(0.42, 0.58, t.r), tailCov);
        const float edge = saturate(Smooth(0.25, 0.42, max(t.r, tailCov)) - cur);
        col = lerp(col, float3(66, 58, 46), 0.6 * edge);
        const float3 paper = float3(206, 192, 158) * (0.94 + 0.10 * Fbm(w * 0.35, 2));
        col = lerp(col, paper, cur);
#endif

        // 6. vignette, inner rim shade, view cone (pergament_map.hlsl step 8)
        const float vig = 1.0 - 0.20 * pow(Smooth(0.55, 1.0, r / R), 1.5);
        const float inner = 1.0 - 0.40 * exp(-(R - r) / (2.6 * u));
        col *= vig * inner;
        const float ang = atan2(s.x, -s.y);
        const float cone = SmoothDown(0.60, 0.38, abs(ang)) * (1.0 - Smooth(8.0 * u, 70.0 * u, r)) * Smooth(3.0 * u, 9.0 * u, r);
        col += (255.0 - col) * 0.08 * cone;

        // 7a. map over drop shadow (premultiplied)
        P.rgb = col / 255.0 * mA + P.rgb * (1.0 - mA);
        P.a = mA + P.a * (1.0 - mA);
    }

    // 7b. bronze rim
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
    return OutputHdr10(P, pc.options.x);                     // hdr10_output.hlsl
#else
    if (pc.options.x > 0.5 && P.a > 0.0)
        P.rgb = SrgbToLinear(saturate(P.rgb / P.a)) * P.a;   // sRGB swapchain: hardware re-encodes
    return P;
#endif
}
