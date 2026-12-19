// Broad ALU opcode coverage in one shader: int/uint/float mixing, bit ops,
// transcendentals, conversions, and a loop with a dynamic trip count.
RWStructuredBuffer<float> Out : register(u0);
StructuredBuffer<uint> In : register(t0);
[numthreads(32, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint  u = In[tid.x];
    int   s = (int)u - 7;
    float f = (float)s * 0.5f;
    f = sqrt(abs(f)) + sin(f) - log2(abs(f) + 1.0f);
    u = (u << 3) ^ (u >> 2);
    u = countbits(u) + firstbithigh(u);
    [loop] for (uint k = 0; k < (u & 7u); k++) f = mad(f, 1.5f, (float)k);
    Out[tid.x] = f + (float)u + (float)clamp(s, -4, 4);
}
