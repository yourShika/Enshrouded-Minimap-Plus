// HDR10 output for the *Hdr* fragment shaders: BT.2020 primaries, SMPTE ST 2084 (PQ).
// tools/build_shaders.ps1 puts this file in front of the shader and defines OUTPUT_PQ. The SDR
// variants are compiled without both, so nothing here can change them.
// The same colour math for the CPU is in src/rework/output_color.h.

float3 HdrLinear(float3 c) { return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4)); }

float3 HdrPq(float3 y)                                   // y = nits / 10000
{
    const float3 p = pow(saturate(y), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375);
}

// P: premultiplied, in sRGB gamma space (the SDR output). white: nits of sRGB white.
float4 OutputHdr10(float4 P, float white)
{
    if (P.a <= 0.0)
        return float4(0.0, 0.0, 0.0, 0.0);
    const float3 c = saturate(P.rgb / P.a);
    const float k = white / 10000.0;

    // Blending runs on PQ values, but the look is defined in sRGB gamma space. The colour stays
    // exact; the coverage is the one whose PQ blend comes closest (least squares) to the gamma
    // blend over a dark, a medium and a light grey. The three differ, so dot(d, d) is never 0.
    float w = P.a;
    if (P.a < 0.999)
    {
        const float3 refs = float3(0.15, 0.50, 0.85);
        const float3 y = dot(c, float3(0.2126, 0.7152, 0.0722)).xxx;
        const float3 pqRefs = HdrPq(HdrLinear(refs) * k);
        const float3 d = HdrPq(HdrLinear(y) * k) - pqRefs;
        w = saturate(dot(d, HdrPq(HdrLinear(lerp(refs, y, P.a)) * k) - pqRefs) / dot(d, d));
    }

    const float3 l = HdrLinear(c) * k;
    const float3 bt2020 = float3(dot(l, float3(0.627403896, 0.329283038, 0.043313066)),
                                 dot(l, float3(0.069097289, 0.919540395, 0.011362316)),
                                 dot(l, float3(0.016391439, 0.088013308, 0.895595253)));
    return float4(HdrPq(bt2020) * w, w);
}
