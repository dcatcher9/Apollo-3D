// One source-space blur shared by both eyes. Keep the colour sum and its
// background weight together through both filter axes and the final upsample.
#include "include/sbs_focus_matte.hlsl"
#include "include/common.hlsl"
RWTexture2D<float4> Background : register(u0);

float4 BackgroundSample(uint2 cell, float2 delta, float4 rect, float2 inset, float2 ab) {
    float2 local = (cell + 0.5 + delta) / fitted;
    float2 uv = clamp(lerp(rect.xy, rect.zw, local), rect.xy + inset, rect.zw - inset);
    [branch] if (FocusTextRoute(uv) == 3u) return 0;
    float3 c = SourceColor.SampleLevel(LinearSampler, uv, 0).rgb;
    if (!all(isfinite(c))) return 0;
    float weight = 1.0 - PersonAlpha(c, ab);
    // Give partly covered hair and clothing less influence on nearby background.
    weight *= weight;
    float3 linear_rgb = color_space == 0 ? RemoveSRGBCurve(c) : c;
    return float4(linear_rgb, 1.0) * weight;
}

// A 16x16 output tile plus an eight-cell apron. Both passes fit in 24 KiB.
groupshared float4 tile[32][32];
groupshared float4 horizontal[32][16];
static const float kernel[9] = {
    1.0, 0.969233, 0.882497, 0.754840, 0.606531,
    0.457833, 0.324652, 0.216265, 0.135335
};

[numthreads(16, 16, 1)]
void main_cs(uint3 group : SV_GroupID, uint3 tid : SV_GroupThreadID) {
    uint w, h;
    SourceColor.GetDimensions(w, h);
    float2 inset = 0.5 / float2(w, h);
    float4 rect = video_roi_active != 0 ? video_roi_source_uv : float4(0, 0, 1, 1);
    // Four stratified taps when downsampling. At 1:1, stay at the pixel centre
    // to avoid pulling a neighbouring foreground texel into the background.
    float2 footprint = (rect.zw - rect.xy) * float2(w, h) / fitted;
    float2 radius = 0.25 * saturate(2.0 - 2.0 / max(footprint, 1.0));
    uint2 origin = group.xy * 16;
    [loop] for (uint i = 0; i < 4; ++i) {
        uint2 p = tid.xy + uint2(i & 1, i >> 1) * 16;
        uint2 cell = uint2(clamp(int2(origin + p) - 8, 0, int2(fitted) - 1));
        float2 ab = Coeff(cell);
        float4 sum = 0;
        [loop] for (uint tap = 0; tap < 4; ++tap) {
            float2 delta = (float2(tap & 1, tap >> 1) * 2 - 1) * radius;
            sum += BackgroundSample(cell, delta, rect, inset, ab);
        }
        tile[p.y][p.x] = sum * 0.25;
    }
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint y = tid.y; y < 32; y += 16) {
        float4 row = tile[y][tid.x + 8];
        [unroll] for (uint k = 1; k <= 8; ++k)
            row += kernel[k] * (tile[y][tid.x + 8 - k] + tile[y][tid.x + 8 + k]);
        horizontal[y][tid.x] = row;
    }
    GroupMemoryBarrierWithGroupSync();
    uint2 dst = origin + tid.xy;
    if (any(dst >= fitted)) return;
    float4 result = horizontal[tid.y + 8][tid.x];
    [unroll] for (uint j = 1; j <= 8; ++j)
        result += kernel[j] * (horizontal[tid.y + 8 - j][tid.x] + horizontal[tid.y + 8 + j][tid.x]);
    // Normalize the kernel so that even very bright scRGB values fit in FP16.
    Background[dst] = result * 0.01064;
}
