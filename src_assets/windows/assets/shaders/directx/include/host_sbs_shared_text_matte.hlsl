// Current shared-warp source authority. No legacy selector, alternate UI map,
// background reconstruction or replacement RGB is defined in this owner.
#ifndef HOST_SBS_SHARED_TEXT_MATTE_HLSL
#define HOST_SBS_SHARED_TEXT_MATTE_HLSL

#include "depth_color.hlsl"

Texture2D<uint> TextMatte : register(t3);
Texture2D<float4> TextBand : register(t4);
StructuredBuffer<uint> SubtitleCondition : register(t5);
StructuredBuffer<uint> TextIdentity : register(t6);

cbuffer HostSbsSubtitleRender : register(b3) {
    uint4 subtitle_render_control; // enabled, color mode, analysis generation lo/hi
    uint4 subtitle_render_source;  // exact analysis source left/top/width/height
};

bool SubtitleRenderAuthorized(out uint2 source_size, out float full_source_plane) {
    source_size = 0u;
    full_source_plane = 0.0f;
    // Reject an absent b3 before touching optional resources.
    if (subtitle_render_control.x != 1u || subtitle_render_control.y > 2u ||
        !WarpAuthorized()) return false;
    uint condition_words, condition_stride, identity_words, identity_stride;
    SubtitleCondition.GetDimensions(condition_words, condition_stride);
    TextIdentity.GetDimensions(identity_words, identity_stride);
    if (condition_words != V2_SUBTITLE_CONDITION_PARAM_WORD_COUNT || condition_stride != 4u ||
        identity_words != V2_TEXT_IDENTITY_WORD_COUNT || identity_stride != 4u)
        return false;
    SourceColor.GetDimensions(source_size.x, source_size.y);
    uint2 analysis_size = subtitle_render_source.zw;
    if (any(source_size == 0u) || any(analysis_size == 0u) ||
        any(analysis_size > V2_TEXT_BAND_MAX_EXTENT) ||
        any(subtitle_render_source.xy > source_size) ||
        any(analysis_size > source_size - subtitle_render_source.xy))
        return false;
    uint2 matte_size, snapshot_size, field_size;
    TextMatte.GetDimensions(matte_size.x,matte_size.y);
    TextBand.GetDimensions(snapshot_size.x, snapshot_size.y);
    BaseParallax.GetDimensions(field_size.x, field_size.y);
    uint4 crop = uint4(TextIdentity[8u], TextIdentity[9u],
                       TextIdentity[10u], TextIdentity[11u]);
    uint4 content = uint4(TextIdentity[16u], TextIdentity[17u],
                          TextIdentity[18u], TextIdentity[19u]);
    if (TextIdentity[0u] != V2_TEXT_IDENTITY_SCHEMA ||
        TextIdentity[1u] != V2_TEXT_IDENTITY_TAG ||
        TextIdentity[2u] != 1u || TextIdentity[23u] != 1u ||
        TextIdentity[22u] != V2_TEXT_IDENTITY_RECIPE ||
        all(uint2(TextIdentity[4u], TextIdentity[5u]) == 0u) ||
        any(uint2(TextIdentity[6u], TextIdentity[7u]) != subtitle_render_control.zw) ||
        any(crop.xy != analysis_size) || crop.w == 0u ||
        crop.z > crop.y || crop.w > crop.y - crop.z ||
        any(matte_size != uint2(crop.x, crop.w)) || any(snapshot_size != matte_size) ||
        any(field_size != uint2(TextIdentity[12u], TextIdentity[13u])) ||
        any(content.xy >= content.zw) || any(content.zw > field_size))
        return false;
    [unroll]
    for (uint word = V2_TEXT_IDENTITY_RESERVED_OFFSET;
         word < V2_TEXT_IDENTITY_WORD_COUNT; ++word) {
        if (TextIdentity[word] != 0u) return false;
    }
    uint2 owner_clock = uint2(TextIdentity[20u], TextIdentity[21u]);
    float4 clock_state = ParallaxState[V2_STATE_VECTOR_GAIN_LAST_OBSERVATION_LOW];
    if (all(owner_clock == 0u) || any(owner_clock != asuint(clock_state.xy)) ||
        TextIdentity[3u] != 0u)
        return false;
    if (video_roi_active == 1.0f) {
        if (!VideoRoiRectValid() || !VideoRoiContentValid(field_size) ||
            any(content != video_roi_tensor_content_rect))
            return false;
        // Integer source geometry and normalized Base embedding must name the same rectangle.
        float4 expected_roi = float4(subtitle_render_source.xy,
            subtitle_render_source.xy + analysis_size) / float4(source_size, source_size);
        if (any(abs(expected_roi - video_roi_source_uv) * float4(source_size, source_size) > 0.25f))
            return false;
    } else if (any(subtitle_render_source.xy != 0u) || any(analysis_size != source_size)) {
        return false;
    }
    uint count = SubtitleCondition[V2_SUBTITLE_CONDITION_PARAM_CURRENT_COUNT_WORD];
    uint kinds = SubtitleCondition[V2_SUBTITLE_CONDITION_PARAM_CURRENT_KIND_MASK_WORD];
    float plane = asfloat(SubtitleCondition[V2_SUBTITLE_CONDITION_PARAM_TARGET_WORD]);
    if (SubtitleCondition[0u] != V2_SUBTITLE_CONDITION_PARAM_SCHEMA ||
        SubtitleCondition[1u] != V2_SUBTITLE_CONDITION_PARAM_TAG ||
        count != 1u || kinds != 0u ||
        SubtitleCondition[V2_SUBTITLE_CONDITION_PARAM_ACTIVE_WORD] !=
            V2_SUBTITLE_CONDITION_PARAM_FULLY_ACTIVE_VALUE ||
        !isfinite(plane) || plane < 0.0f || plane > V2_DIRECT_CONTAINER_LIMIT)
        return false;
    full_source_plane = plane * ((float)analysis_size.x / (float)source_size.x);
    return true;
}

float3 SubtitleDisplayRoundTrip(float3 native_color) {
    float3 display = DepthColorToSrgb(native_color, subtitle_render_control.y);
    return float3(f16tof32(f32tof16(display.r)),
                  f16tof32(f32tof16(display.g)),
                  f16tof32(f32tof16(display.b)));
}

bool TextMatteContributor(int2 full_pixel) {
    int2 local = full_pixel - int2(subtitle_render_source.xy) -
        int2(0, (int)TextIdentity[10u]);
    int2 size = int2(TextIdentity[8u], TextIdentity[11u]);
    if(any(local<0)||any(local>=size))return false;
    uint matte=TextMatte.Load(int3(local,0));
    if(matte==0u)return false;  // text (1) and a corner logo (2) are held alike
    float4 reference = TextBand.Load(int3(local, 0));
    float3 current = SourceColor.Load(int3(full_pixel, 0)).rgb;
    if (reference.a != 1.0f || any(!isfinite(reference.rgb)) ||
        any(reference.rgb < 0.0f) || any(reference.rgb > 1.0f) ||
        any(!isfinite(current)))
        return false;
    float3 display = SubtitleDisplayRoundTrip(current);
    return all(isfinite(display)) &&
        all(abs(display - reference.rgb) <= V2_TEXT_BAND_RGB_DISTANCE);
}

float4 BackgroundOriginalSample(float2 uv) {
    uv.x=saturate(uv.x);return SourceColor.Sample(LinearSampler,uv);
}
#endif
