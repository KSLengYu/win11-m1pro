// Minimal compute: element-wise add over a UAV. Exercises the simplest possible
// DXIL: thread ID, two raw-buffer loads, an add, one store.
RWStructuredBuffer<float> Out : register(u0);
StructuredBuffer<float> A : register(t0);
StructuredBuffer<float> B : register(t1);
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    Out[tid.x] = A[tid.x] + B[tid.x];
}
