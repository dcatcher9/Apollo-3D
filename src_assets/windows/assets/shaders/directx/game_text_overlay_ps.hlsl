// SPDX-License-Identifier: GPL-3.0-only
// Premultiplied ink stays rigid. Convert the shared ROI-local plane to source U
// exactly once, using the same eye convention and content fit as the scene.
Texture2D<float4> Ink : register(t0);
Buffer<uint> Plane : register(t1);
SamplerState LinearClamp : register(s0);
cbuffer Layer : register(b6) {
    float4 rect;
    uint top, first, endRow, haveBefore;
    float white;
    uint linearCapture;
    float2 fit;
    uint4 region;
};
float4 main_ps(float4 position : SV_Position, float2 packed : TEXCOORD0) : SV_Target {
    float2 uv = (float2(frac(2 * packed.x), packed.y) - 0.5f) / fit + 0.5f;
    uint width,height;
    Ink.GetDimensions(width,height);
    if (any(uv < 0) || any(uv >= 1)) discard;
    // Clip the destination before translating the sample. A window owns neither
    // the neighbouring desktop nor the part of its client outside the analysis.
    float2 dst = uv * float2(width, height);
    float2 client = (dst - rect.xy) * rect.zw;
    if (any(dst < region.xy) || any(dst >= region.zw) || any(client < 0) || any(client >= 1)) discard;
    float q = asfloat(Plane[0]) * (float(region.z - region.x) / float(width));
    uv.x += packed.x > 0.5f ? q : -q;
    if (any(uv < 0) || any(uv >= 1) || uv.y * height < first || uv.y * height >= endRow) discard;
    uv.y = clamp(uv.y, (first + 0.5f)/height, (endRow - 0.5f)/height);
    return Ink.SampleLevel(LinearClamp, uv, 0);
}
