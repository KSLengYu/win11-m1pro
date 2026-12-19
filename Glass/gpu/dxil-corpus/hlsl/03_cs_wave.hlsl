// SM6 wave intrinsics. AGX has its own quad/simd ops; this is the vector for
// checking that wave-level DXIL ops map rather than being scalarised.
RWStructuredBuffer<uint> Out : register(u0);
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint lane = WaveGetLaneIndex();
    uint sum  = WaveActiveSum(lane);
    uint bal  = WaveActiveCountBits(lane > 8);
    Out[tid.x] = sum + bal + WaveReadLaneFirst(lane);
}
