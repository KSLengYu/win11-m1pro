// Device-scope atomics on a UAV. Distinct AGX encoding from plain stores.
RWStructuredBuffer<uint> Counter : register(u0);
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint prev;
    InterlockedAdd(Counter[0], 1, prev);
    InterlockedMax(Counter[1], tid.x);
    Counter[2 + tid.x] = prev;
}
