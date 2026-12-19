// Pixel shader, no resources. Smallest possible fragment-stage DXIL, and the
// natural counterpart to 05 for a first end-to-end triangle.
struct PSIn { float4 pos : SV_Position; float4 col : COLOR; };
float4 main(PSIn i) : SV_Target
{
    return i.col;
}
