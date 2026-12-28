#define main_ps ordinary_ps
#include "include/sbs_reprojection_v2_common.hlsl"
#undef main_ps
#include "include/host_sbs_shared_text_matte.hlsl"

StructuredBuffer<float> Coefficients : register(t6);
cbuffer FocusParams : register(b4) {
    uint2 fitted;
    uint color_space;
    uint reserved;
};

float2 Coeff(uint2 p) {
    uint2 size = max(fitted, 160u);
    p = min(p, fitted - 1);
    uint i = p.y * size.x + p.x;
    return float2(Coefficients[i], Coefficients[i + size.x * size.y]);
}

float PersonAlpha(float3 rgb, float2 ab) {
    float guide = dot(DepthColorToSrgb(rgb, color_space), float3(1, 1, 1) / 3);
    return saturate(ab.x * guide + ab.y);
}

// Both passes filter the same native colour. A linear sample counts as ink if any contributing
// texel is current ink, including fractional stereo shifts. Packed diagnostic codes: 1 marked but
// not authorized, 2 marked but the colour has changed, 3 ink.
uint FocusTextRoute(float2 uv) {
    [branch] if (subtitle_render_control.x != 1u) return 0u;
    uint2 size;
    SourceColor.GetDimensions(size.x, size.y);
    float2 p = saturate(uv) * size - 0.5;
    // Ignore rounding noise below half a D3D linear sampler subtexel.
    int2 lo = int2(floor(p + 1.0 / 512.0));
    int2 hi = int2(ceil(p - 1.0 / 512.0));
    int2 origin = int2(subtitle_render_source.xy) + int2(0, TextIdentity[10u]);
    int2 a = lo - origin, b = hi - origin;
    [branch] if (any(b < 0) || any(a >= int2(TextIdentity[8u], TextIdentity[11u]))) return 0u;
    // Out-of-bounds Load is zero. Only run the full identity and source RGB
    // checks for candidates, never authorize protection from the mask alone.
    uint ink = TextMatte.Load(int3(a, 0)) | TextMatte.Load(int3(b, 0)) |
               TextMatte.Load(int3(a.x, b.y, 0)) | TextMatte.Load(int3(b.x, a.y, 0));
    [branch] if (!ink) return 0u;
    [branch] if (!SubtitleRenderAuthorized(size)) return 1u;
    // Usually one or two distinct texels. Keep the colour validation out
    // of the unrolled filter to avoid replicating the HDR transform.
    [loop] for (int y = lo.y; y <= hi.y; ++y) {
        [loop] for (int x = lo.x; x <= hi.x; ++x) {
            if (TextMatteContributor(int2(x, y))) return 3u;
        }
    }
    return 2u;
}
