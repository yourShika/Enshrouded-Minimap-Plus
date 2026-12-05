// Pergament sprites: one 6-vertex quad per sprite, all parameters in push constants
// (docs/pergament-rework.md, sections 8.4 and 8.6). Output is premultiplied alpha.
//   mode 0  atlas icon (premultiplied texel) tinted by color.rgb, times color.a
//   mode 1  atlas shadow: texel alpha only, colour from color.rgb
//   mode 2  procedural N badge (shadow, gradient body, ring, SDF glyph)
//   mode 3  diamond: fill color, outline color2; uv.x = half diagonal px, uv.y = outline width px
//   mode 4  soft dot: uv.x = radius px, colour color
//   mode 5  dashed altar square in a north-up local frame (rotation -heading): uv = half edge px,
//           line width px, dash period px, dash length px; color = line rgb/alpha; color2 = disc
//           centre px, clip radius px, fill alpha; misc2.z = underlay alpha. Dash centres sit on
//           the corners, so the pattern is anchored to the square and never crawls.
//   mode 6  soft ring: uv.x = radius px, uv.y = width px (radius 0 = soft glow)
//   mode 7  chevron pointing along local +x: uv.x = arm px, uv.y = stroke px, uv.z = underlay
//           extra width px; color = stroke, color2 = underlay rgb/alpha
//   mode 8  rounded box (loot menu panel, row band, divider, badge; docs/loot-menu.md 4.4):
//           uv = half width px, half height px, corner radius px, border width px (inside the
//           edge); color = fill rgb/alpha; color2 = border rgb/alpha; misc2.z = drop-shadow size
//           px (0 = none), misc2.w = shadow alpha; misc2.x = parchment grain 0..1 (edge tint,
//           fibres and an inner gold rule; 0 = flat fill)
//   mode 9  toggle pill: uv.x = knob position 0 (left) .. 1 (right), uv.y = half width px,
//           uv.z = half height px, uv.w = border px; color = track rgb, alpha scales the whole
//           pill; color2 = border rgb/alpha. The knob colour is fixed (246,236,210).
// Procedural shapes antialias with alpha = saturate(0.5 - sdf_px).

struct SpritePush              // 96 bytes
{
    float4 rect;               // centerX, centerY (px), halfWidth, halfHeight (px)
    float4 uv;                 // atlas u0, v0, u1, v1 (modes 0, 1) | procedural params (modes 2-4)
    float4 color;              // rgb 0..1, alpha
    float4 color2;             // outline rgb, outline alpha (mode 3)
    float4 misc;               // mode, rotationRad, 2/width, 2/height
    float4 misc2;              // uiScale, srgbTarget (HDR10: white nits), reserved x2
};
[[vk::push_constant]] SpritePush pc;

[[vk::combinedImageSampler]][[vk::binding(0, 0)]] Texture2D<float4> atlasTex;
[[vk::combinedImageSampler]][[vk::binding(0, 0)]] SamplerState atlasSmp;

struct VsOut
{
    float4 pos : SV_Position;
    [[vk::location(0)]] float2 local : TEXCOORD0;   // unrotated pixel offset from the sprite centre
    [[vk::location(1)]] float2 uv : TEXCOORD1;
};

VsOut vsmain(uint id : SV_VertexID)
{
    float2 q = float2((id == 1 || id == 2 || id == 4) ? 1.0 : 0.0,
                      (id == 2 || id == 4 || id == 5) ? 1.0 : 0.0);
    float2 local = (q * 2.0 - 1.0) * pc.rect.zw;
    float c = cos(pc.misc.y), s = sin(pc.misc.y);
    float2 rotated = float2(c * local.x - s * local.y, s * local.x + c * local.y);
    VsOut o;
    o.pos = float4((pc.rect.xy + rotated) * pc.misc.zw - 1.0, 0.0, 1.0);
    o.local = local;
    o.uv = lerp(pc.uv.xy, pc.uv.zw, q);
    return o;
}

float Cover(float sdf) { return saturate(0.5 - sdf); }

float SegmentDistance(float2 p, float2 a, float2 b)
{
    float2 pa = p - a, ba = b - a;
    float h = saturate(dot(pa, ba) / dot(ba, ba));
    return length(pa - ba * h);
}

float4 Over(float4 dst, float3 rgb, float a)   // premultiplied "a over dst"
{
    return float4(rgb * a + dst.rgb * (1.0 - a), a + dst.a * (1.0 - a));
}

float4 NorthBadge(float2 p, float u)
{
    const float br = 7.4 * u;
    float4 P = float4(0.0, 0.0, 0.0, 0.0);
    P = Over(P, float3(0.0, 0.0, 0.0), Cover(length(p - float2(0.0, 1.0 * u)) - (br + 1.0 * u)) * (80.0 / 255.0));

    const float2 dir = float2(0.34202, 0.93969);                       // 70 degrees, y down
    const float t = saturate(0.5 + dot(p, dir) / (2.0 * br * 1.282));
    const float3 body = lerp(float3(96, 73, 46), float3(36, 27, 18), t) / 255.0;
    const float rp = length(p);
    P = Over(P, body, Cover(rp - br));
    P = Over(P, float3(178, 140, 88) / 255.0, Cover(abs(rp - (br - 0.5 * u)) - 0.5 * u));

    const float2 g = p - float2(0.0, 0.5 * u);
    const float sx = 2.4 * u, sy = 3.0 * u, serif = 0.9 * u;
    float d = SegmentDistance(g, float2(-sx, -sy), float2(-sx, sy)) - 0.45 * u;         // thin stems
    d = min(d, SegmentDistance(g, float2(sx, -sy), float2(sx, sy)) - 0.45 * u);
    d = min(d, SegmentDistance(g, float2(-sx, -sy), float2(sx, sy)) - 0.75 * u);         // thick diagonal
    d = min(d, SegmentDistance(g, float2(-sx - serif, -sy), float2(-sx + serif, -sy)) - 0.3 * u);
    d = min(d, SegmentDistance(g, float2(sx - serif, -sy), float2(sx + serif, -sy)) - 0.3 * u);
    d = min(d, SegmentDistance(g, float2(-sx - serif, sy), float2(-sx + serif, sy)) - 0.3 * u);
    P = Over(P, float3(236, 218, 176) / 255.0, Cover(d) * Cover(rp - br));
    return P;
}

float RoundBoxSdf(float2 p, float2 halfSize, float radius)
{
    const float2 q = abs(p) - halfSize + radius;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
}

float Hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float ValueNoise(float2 p)
{
    const float2 i = floor(p), f = frac(p);
    const float2 w = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(Hash21(i), Hash21(i + float2(1, 0)), w.x),
                lerp(Hash21(i + float2(0, 1)), Hash21(i + float2(1, 1)), w.x), w.y);
}

float4 MenuPanel(float2 p)
{
    const float2 hb = pc.uv.xy;
    const float radius = min(pc.uv.z, min(hb.x, hb.y));
    const float bw = pc.uv.w;
    const float sd = RoundBoxSdf(p, hb, radius);
    float4 P = float4(0.0, 0.0, 0.0, 0.0);
    if (pc.misc2.z > 0.0)
    {
        const float s = pc.misc2.z;
        const float ss = RoundBoxSdf(p - float2(0.0, 0.35 * s), hb, radius);
        P = Over(P, float3(0.0, 0.0, 0.0), (1.0 - smoothstep(-0.5 * s, s, ss)) * pc.misc2.w);
    }
    float3 fill = pc.color.rgb;
    const float grain = pc.misc2.x;
    if (grain > 0.0)
    {
        const float inner = saturate(-sd / (0.30 * min(hb.x, hb.y)));            // 0 at the edge
        const float edgeTint = 1.0 - 0.11 * grain * (1.0 - smoothstep(0.0, 1.0, inner));
        // Stains on rotated coordinates (two octaves), so the value-noise lattice never shows
        // as straight vertical or horizontal seams; fine fibres stay horizontal.
        const float2 r = float2(0.8660 * p.x - 0.5 * p.y, 0.5 * p.x + 0.8660 * p.y);
        const float fibres = ValueNoise(p * float2(0.03, 0.25) + float2(3.1, 1.7)) - 0.5;
        const float blot = 0.65 * (ValueNoise(r * 0.012 + 7.3) - 0.5) + 0.35 * (ValueNoise(r.yx * 0.031 + 2.1) - 0.5);
        fill *= edgeTint * (1.0 + grain * (0.03 * fibres + 0.07 * blot));
    }
    P = Over(P, fill, Cover(sd) * pc.color.a);
    if (bw > 0.0)
    {
        P = Over(P, pc.color2.rgb, Cover(abs(sd + 0.5 * bw) - 0.5 * bw) * pc.color2.a);
        if (grain > 0.0)                                                            // inner gold rule
            P = Over(P, float3(178.0, 140.0, 88.0) / 255.0, Cover(abs(sd + 3.0 * bw) - 0.35 * bw) * 0.55 * grain);
    }
    return P;
}

float4 MenuPill(float2 p)
{
    const float t = saturate(pc.uv.x), hw = pc.uv.y, hh = pc.uv.z, bw = pc.uv.w;
    const float sd = RoundBoxSdf(p, float2(hw, hh), hh);
    const float depth = 1.0 - 0.16 * saturate(1.0 - (p.y + hh) / (0.9 * hh));     // inner shade at the top
    float4 P = float4(pc.color.rgb * depth, 1.0) * Cover(sd);
    P = Over(P, pc.color2.rgb, Cover(abs(sd + 0.5 * bw) - 0.5 * bw) * pc.color2.a);
    const float kr = hh - max(2.0, 1.6 * bw);
    const float kx = lerp(-hw + hh, hw - hh, t);
    P = Over(P, float3(0.0, 0.0, 0.0), Cover(length(p - float2(kx, 0.18 * kr)) - kr - 0.6) * 0.30);
    const float kd = length(p - float2(kx, 0.0)) - kr;
    const float3 knob = float3(246.0, 236.0, 210.0) / 255.0 * (1.0 - 0.10 * saturate((p.y + kr) / (2.0 * kr)));
    P = Over(P, knob, Cover(kd));
    P = Over(P, float3(46.0, 26.0, 12.0) / 255.0, Cover(abs(kd + 0.45) - 0.45) * 0.35);
    return P * pc.color.a;
}

float3 SrgbToLinear(float3 c)
{
    return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4));
}

float4 psmain(VsOut i) : SV_Target
{
    const int mode = (int)(pc.misc.x + 0.5);
    float4 P;
    if (mode == 0)
    {
        const float4 t = atlasTex.SampleLevel(atlasSmp, i.uv, 0);
        P = float4(t.rgb * pc.color.rgb, t.a) * pc.color.a;
    }
    else if (mode == 1)
    {
        const float a = atlasTex.SampleLevel(atlasSmp, i.uv, 0).a * pc.color.a;
        P = float4(pc.color.rgb * a, a);
    }
    else if (mode == 2)
    {
        P = NorthBadge(i.local, pc.misc2.x) * pc.color.a;
    }
    else if (mode == 3)
    {
        const float2 a = abs(i.local);
        const float d = (a.x + a.y - pc.uv.x) * 0.70710678;
        P = float4(pc.color.rgb, 1.0) * (Cover(d) * pc.color.a);
        P = Over(P, pc.color2.rgb, Cover(abs(d) - 0.5 * pc.uv.y) * pc.color2.a);
    }
    else if (mode == 5)
    {
        const float2 p = i.local;
        const float h = pc.uv.x, lw = pc.uv.y, period = pc.uv.z, dashLen = pc.uv.w;
        const float2 q = abs(p) - h;
        const float sd = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0);       // box SDF, px
        const float along = abs(p.x) > abs(p.y) ? p.y : p.x;                    // edge coordinate
        const float k = abs(frac((along + h) / period + 0.5) - 0.5) * period;   // to the nearest dash centre
        const float u = pc.misc2.x;
        P = float4(pc.color.rgb, 1.0) * (pc.color2.w * Cover(sd + 0.5 * lw));  // fill, inside the line
        P = Over(P, float3(46.0, 26.0, 12.0) / 255.0,
            Cover(abs(sd) - 0.5 * lw - 0.6 * u) * Cover(k - 0.5 * dashLen - 0.4 * u) * pc.misc2.z);
        P = Over(P, pc.color.rgb, Cover(abs(sd) - 0.5 * lw) * Cover(k - 0.5 * dashLen) * pc.color.a);
        P *= Cover(length(i.pos.xy - pc.color2.xy) - pc.color2.z);             // disc clip
    }
    else if (mode == 6)
    {
        const float x = (length(i.local) - pc.uv.x) / max(0.5 * pc.uv.y, 0.5);
        P = float4(pc.color.rgb, 1.0) * (pc.color.a * exp(-x * x));
    }
    else if (mode == 7)
    {
        const float a = pc.uv.x;
        const float d = min(SegmentDistance(i.local, float2(-0.5 * a, -a), float2(0.5 * a, 0.0)),
                            SegmentDistance(i.local, float2(0.5 * a, 0.0), float2(-0.5 * a, a))) - 0.5 * pc.uv.y;
        P = float4(pc.color2.rgb, 1.0) * (Cover(d - 0.5 * pc.uv.z) * pc.color2.a);
        P = Over(P, pc.color.rgb, Cover(d) * pc.color.a);
    }
    else if (mode == 8)
    {
        P = MenuPanel(i.local);
    }
    else if (mode == 9)
    {
        P = MenuPill(i.local);
    }
    else
    {
        P = float4(pc.color.rgb, 1.0) * (Cover(length(i.local) - pc.uv.x) * pc.color.a);
    }

#if OUTPUT_PQ
    return OutputHdr10(P, pc.misc2.y);                       // hdr10_output.hlsl
#else
    if (pc.misc2.y > 0.5 && P.a > 0.0)
        P.rgb = SrgbToLinear(saturate(P.rgb / P.a)) * P.a;
    return P;
#endif
}
