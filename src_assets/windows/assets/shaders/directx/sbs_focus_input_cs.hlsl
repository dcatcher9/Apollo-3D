#include "include/depth_color.hlsl"

Texture2D<float4> Source : register(t0);
RWStructuredBuffer<float> Input : register(u0);
cbuffer FocusInput : register(b0) {
    uint2 origin;
    uint2 extent;
    uint2 fitted;
    uint color_space;
    uint reserved;
};

float3 Pixel(uint2 p) {
    float3 rgb = Source.Load(int3(origin + min(p, extent - 1), 0)).rgb;
    return all(isfinite(rgb)) ? DepthColorToSrgb(rgb, color_space) : 0;
}

[numthreads(16, 16, 1)]
void main_cs(uint3 id : SV_DispatchThreadID) {
    uint2 size = max(fitted, 160u);
    if (any(id.xy >= size)) return;
    float2 p = max(0, (min(id.xy, fitted - 1) + 0.5) * extent / fitted - 0.5);
    uint2 base = uint2(p);
    float2 f = frac(p);
    float3 rgb = lerp(lerp(Pixel(base), Pixel(base + uint2(1, 0)), f.x),
                      lerp(Pixel(base + uint2(0, 1)), Pixel(base + 1), f.x), f.y);
    uint i = id.y * size.x + id.x;
    uint plane = size.x * size.y;
    Input[i] = rgb.r;
    Input[i + plane] = rgb.g;
    Input[i + 2 * plane] = rgb.b;
}
