// Vertex shader with a constant buffer. Covers SV_Position output and cbuffer
// loads -- the vertex path's minimum viable case.
cbuffer Transform : register(b0) { float4x4 mvp; float4 tint; };
struct VSIn  { float3 pos : POSITION; float4 col : COLOR; };
struct VSOut { float4 pos : SV_Position; float4 col : COLOR; };
VSOut main(VSIn v)
{
    VSOut o;
    o.pos = mul(mvp, float4(v.pos, 1.0));
    o.col = v.col * tint;
    return o;
}
