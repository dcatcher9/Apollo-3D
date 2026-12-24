// Sampled diagnostics only. Native counts describe unique marked texels.
// Packed counts come from the actual pixel shader, after per-eye warping.
#include "include/sbs_reprojection_v2_common.hlsl"
#include "include/host_sbs_shared_text_matte.hlsl"

Texture2D<uint> Routes : register(t6);
RWTexture2D<uint> Stats : register(u0);
groupshared uint bins[8];

[numthreads(16, 16, 1)]
void main_cs(uint3 tid : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
    if (lane < 8u) bins[lane] = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint2 size;
    Routes.GetDimensions(size.x, size.y);
    if (all(tid.xy < size)) {
        uint code = Routes.Load(int3(tid.xy, 0));
        if (code >= 1u && code <= 3u)
            InterlockedAdd(bins[(tid.x < size.x / 2u ? 1u : 4u) + code], 1u);
    }
    [branch] if (subtitle_render_control.x == 1u) {
        uint2 extent;
        TextMatte.GetDimensions(extent.x, extent.y);
        if (all(tid.xy == 0u)) {
            uint2 source;
            Stats[uint2(8, 0)] = 1u;
            Stats[uint2(9, 0)] = SubtitleRenderAuthorized(source) ? 1u : 0u;
        }
        [branch] if (all(tid.xy < extent) && TextMatte.Load(int3(tid.xy, 0))) {
            InterlockedAdd(bins[0], 1u);
            uint2 source;
            if (SubtitleRenderAuthorized(source)) {
                uint2 pixel = tid.xy + subtitle_render_source.xy + uint2(0, TextIdentity[10u]);
                if (TextMatteContributor(int2(pixel))) InterlockedAdd(bins[1], 1u);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane < 8u) {
        if (bins[lane]) InterlockedAdd(Stats[uint2(lane, 0)], bins[lane]);
    }
}
