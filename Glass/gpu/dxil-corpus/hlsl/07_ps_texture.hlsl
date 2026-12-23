// Texture + sampler in the fragment stage. Exercises descriptor binding and
// the sample opcode -- the area where agx-genxml-pack-core currently has NO
// texture/PBE descriptor encoding, so this vector maps a known gap.
Texture2D<float4> Tex : register(t0);
SamplerState Samp : register(s0);
struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
float4 main(PSIn i) : SV_Target
{
    return Tex.Sample(Samp, i.uv) * 2.0;
}
