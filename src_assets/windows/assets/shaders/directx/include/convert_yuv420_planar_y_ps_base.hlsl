Texture2D image : register(t0);
SamplerState def_sampler : register(s0);

cbuffer color_matrix_cbuffer : register(b0) {
    float4 color_vec_y;
    float4 color_vec_u;
    float4 color_vec_v;
    float2 range_y;
    float2 range_uv;
};

#include "include/base_vs_types.hlsl"
#include "include/convert_yuv420_sampling.hlsl"

float main_ps(vertex_t input) : SV_Target
{
    // A normalized interpolant can straddle the adjacent texel at full SBS
    // width. Use the very same FP16 pixel as the fused luma path before PQ.
    float3 source;
    [branch] if (packed_eye_width != 0u) {
        source = image.Load(int3(input.viewpoint_pos.xy, 0)).rgb;
    } else {
        source = image.Sample(def_sampler, input.tex_coord, 0).rgb;
    }
    float3 rgb = CONVERT_FUNCTION(source);

    float y = dot(color_vec_y.xyz, rgb) + color_vec_y.w;

    return y * range_y.x + range_y.y;
}
