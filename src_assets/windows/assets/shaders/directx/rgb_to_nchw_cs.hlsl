// Area-resizes the captured picture to the model's NCHW float input.
#include "rgb_to_nchw_common.hlsl"

[numthreads(16, 16, 1)]
void main(uint3 DTid : SV_DispatchThreadID) {
    WriteModelInput(DTid, false, int2(0, 0), uint2(0u, 0u), false);
}
