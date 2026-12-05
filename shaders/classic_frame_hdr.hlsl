// Classic style, HDR10 only: the textured frame (straight alpha). It replaces
// assets/embervale_minimap_frame.frag.spv and uses the same vertex shader, descriptor and
// texture. Output is premultiplied; OutputHdr10 is in hdr10_output.hlsl.

struct FramePush
{
    [[vk::offset(32)]] float white;                      // the vertex shader uses bytes 0..31
};
[[vk::push_constant]] FramePush pc;

[[vk::combinedImageSampler]][[vk::binding(0, 0)]] Texture2D<float4> frameTex;
[[vk::combinedImageSampler]][[vk::binding(0, 0)]] SamplerState frameSmp;

float4 psmain([[vk::location(0)]] float2 uv : TEXCOORD0) : SV_Target
{
    const float4 t = frameTex.Sample(frameSmp, uv);
    return OutputHdr10(float4(t.rgb * t.a, t.a), pc.white);
}
