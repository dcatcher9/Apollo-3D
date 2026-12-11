Texture2D<float4> InputTexture : register(t0);
RWStructuredBuffer<float> TextMaskInput : register(u0);
RWTexture2D<float4> TextBand : register(u1);

#include "include/depth_color.hlsl"
#include "include/depth_coordinate_v2_contract.generated.hlsl"

// The band input is authenticated only as part of the generated V2 contract.  Never let a
// stale generated header silently fall back to a same-shaped but unauthenticated local ABI.
#if !defined(V2_TEXT_MASK_INPUT_N) || !defined(V2_TEXT_MASK_INPUT_C) || \
    !defined(V2_TEXT_MASK_INPUT_WIDTH) || !defined(V2_TEXT_MASK_INPUT_HEIGHT)
#error "Generated V2 band input contract macros are required"
#endif

cbuffer TextMaskPreprocessConstants : register(b0) {
    uint source_w;
    uint source_h;
    uint crop_top;
    uint crop_height;
    uint color_mode;
    uint source_left;
    uint source_top;
    uint reserved;
    // The network's picture of this one: the trained shape nearest the picture's own, which the
    // host chooses (models::text_mask_shape_for).
    uint map_w;
    uint map_h;
    uint2 unused;
};

#define TEXT_MASK_WIDTH map_w
#define TEXT_MASK_HEIGHT map_h

// A band pixel as the network sees it: display colour held to 0..1, and black where the
// captured value is not a number.
float4 Shown(uint2 band_pixel) {
    float3 captured = InputTexture.Load(int3(
        int2(source_left + band_pixel.x, source_top + crop_top + band_pixel.y), 0)).rgb;
    float3 display = DepthColorToSrgb(captured, color_mode);
    return all(isfinite(captured)) && all(isfinite(display)) ? float4(saturate(display), 1.0f) : float4(0, 0, 0, 0);
}

// A cell of the network's input is the plain mean of the band pixels it covers, from
// floor(i * W / map_w) up to ceil((i + 1) * W / map_w) and the same in height: the "area" reduction
// the network was trained on. A point sample or a 2x2 blend at a 4:1 reduction would show it
// aliasing it never saw.
float3 CellMean(uint2 cell, bool capture_band) {
    uint x_begin = (cell.x * source_w) / TEXT_MASK_WIDTH;
    uint x_end = ((cell.x + 1u) * source_w + TEXT_MASK_WIDTH - 1u) / TEXT_MASK_WIDTH;
    uint y_begin = (cell.y * crop_height) / TEXT_MASK_HEIGHT;
    uint y_end = ((cell.y + 1u) * crop_height + TEXT_MASK_HEIGHT - 1u) / TEXT_MASK_HEIGHT;
    float3 sum = float3(0.0f, 0.0f, 0.0f);
    [loop]
    for (uint y = y_begin; y < y_end; ++y) {
        [loop]
        for (uint x = x_begin; x < x_end; ++x) {
            float4 pixel = Shown(uint2(x, y));
            sum += pixel.rgb;
            // Adjacent area windows can overlap. Only the half-open interval from
            // ceil(begin) to ceil(end) owns the native write, even when upsampling.
            // Reuse the same conversion for both outputs, including invalid alpha.
            if (capture_band && x * TEXT_MASK_WIDTH >= cell.x * source_w &&
                y * TEXT_MASK_HEIGHT >= cell.y * crop_height) {
                TextBand[uint2(x, y)] = pixel;
            }
        }
    }
    return sum / float(max(1u, (x_end - x_begin) * (y_end - y_begin)));
}

// Plane order R, G, B, values 0..1; the network holds its own mean and deviation.
[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint texture_w = 0u;
    uint texture_h = 0u;
    InputTexture.GetDimensions(texture_w, texture_h);
    if (id.x >= TEXT_MASK_WIDTH || id.y >= TEXT_MASK_HEIGHT || source_w == 0u || source_h == 0u ||
        TEXT_MASK_WIDTH * TEXT_MASK_HEIGHT > V2_TEXT_MASK_INPUT_WIDTH * V2_TEXT_MASK_INPUT_HEIGHT ||
        crop_height == 0u || crop_top > source_h ||
        crop_height > source_h - crop_top || reserved != 0u ||
        source_left > texture_w || source_w > texture_w - source_left ||
        source_top > texture_h || source_h > texture_h - source_top) {
        return;
    }
    uint band_width, band_height;
    TextBand.GetDimensions(band_width, band_height);
    float3 rgb = CellMean(id.xy, band_width == source_w && band_height == crop_height);
    uint index = id.y * TEXT_MASK_WIDTH + id.x;
    uint stride = TEXT_MASK_WIDTH * TEXT_MASK_HEIGHT;
    TextMaskInput[index] = rgb.r;
    TextMaskInput[index + stride] = rgb.g;
    TextMaskInput[index + 2u * stride] = rgb.b;
}
