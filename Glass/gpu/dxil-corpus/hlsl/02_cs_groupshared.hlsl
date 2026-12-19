// Groupshared memory + barrier. This is the first shader that requires the
// backend to model a scratch/threadgroup address space and a real barrier,
// which on AGX is a distinct memory space rather than a generic pointer.
RWStructuredBuffer<float> Out : register(u0);
StructuredBuffer<float> In : register(t0);
groupshared float tile[64];
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID, uint gi : SV_GroupIndex)
{
    tile[gi] = In[tid.x];
    GroupMemoryBarrierWithGroupSync();
    Out[tid.x] = tile[63 - gi];
}
