// SPDX-License-Identifier: GPL-3.0-only
// Gather signed Base values at confirmed ink centres, excluding padding, whitespace
// and any unresolved pixels left in the scene. One sample per visible native pixel.
Texture2D<float4> Ink : register(t0);
Texture2D<float> Base : register(t1);
Texture2D<uint> Matte : register(t2);
RWBuffer<uint> Keys : register(u0);
RWBuffer<uint> Plane : register(u1);
cbuffer Layer : register(b6) {
    float4 rect;
    uint top, first, endRow, haveBefore;
    float white;
    uint linearCapture;
    float2 fit;
    uint4 region;
};
cbuffer Field : register(b7) { uint4 content; };

float Parallax(uint2 p) {
    float2 uv = (float2(p - region.xy) + 0.5f) / float2(region.zw - region.xy);
    float2 pos = content.xy + uv * (content.zw - content.xy) - 0.5f;
    pos = clamp(pos, float2(content.xy), float2(content.zw - 1u));
    uint2 a = uint2(pos), b = min(a + 1u, content.zw - 1u);
    float2 f = frac(pos);
    return lerp(lerp(Base[a], Base[uint2(b.x, a.y)], f.x),
                lerp(Base[uint2(a.x, b.y)], Base[b], f.x), f.y);
}

groupshared uint count, start;
[numthreads(16, 16, 1)]
void main_cs(uint3 tid : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
    if (!lane) count = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint2 p = tid.xy + uint2(region.x, first);
    uint slot = 0xffffffffu, key = 0u;
    if (p.x < region.z && p.y < endRow && Ink[p].a > 0 &&
        Matte[p - uint2(region.x, top)] != 0u) {
        float value = Parallax(p);
        if (isfinite(value)) {
            uint bits = asuint(value);
            key = bits ^ ((bits >> 31u) ? 0xffffffffu : 0x80000000u);
            InterlockedAdd(count, 1u, slot);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (!lane && count) InterlockedAdd(Plane[0], count, start);
    GroupMemoryBarrierWithGroupSync();
    if (slot != 0xffffffffu) Keys[start + slot] = key;
}
