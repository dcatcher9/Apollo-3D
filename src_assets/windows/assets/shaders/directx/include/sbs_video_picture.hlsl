// Source UV is measured over the desktop. The depth grid can cover a different
// rectangle and can itself contain padding. Never use those bounds as a matte.
float2 VideoTexel(float2 uv) {
    float2 halfTexel = min(0.5f / LetterSourceSize(), 0.5f * (video_picture_uv.zw - video_picture_uv.xy));
    return clamp(uv, video_picture_uv.xy + halfTexel, video_picture_uv.zw - halfTexel);
}

// Limit a backward step towards an inset edge. For a step of length s,
// subtract s*(1-d/(3s))^2 until the output has 3s of room. The remaining
// source distance increases from zero with slope 1/3, joining the ordinary
// lookup with unit slope. Clamping alone would repeat one texel across a gap.
float2 VideoOrigin(float2 shown, float2 source) {
    float2 delta = source - shown;
    float2 room = delta < 0.0f ? shown - video_picture_uv.xy : video_picture_uv.zw - shown;
    float2 inset = delta < 0.0f ? video_picture_uv.xy : 1.0f - video_picture_uv.zw;
    float2 t = saturate(1.0f - room / max(3.0f * abs(delta), 1e-7f));
    return VideoTexel(source - (inset > 0.0f ? delta * t * t : 0.0f));
}

float2 SourcePlaceKnown(float2 shown, float eye_sign, float radius, out float2 coverage, AnalysedPicture picture);

// Exterior coverage comes entirely from the same projected geometry as
// the interior. A rotated tap spans a quarter pixel along each axis.
float ProjectedArea(float2 src, float2 pixel) {
    float2 room = min(src - video_picture_uv.xy, video_picture_uv.zw - src);
    float2 coverage = saturate(0.5f + 4.0f * room / pixel);
    return coverage.x * coverage.y;
}

// Average premultiplied colour. A projected sample can be inside the video
// even if this pixel's centre falls outside the source across an occlusion.
float VideoCoverage(float2 shown, float eye, float2 pixel, out float3 projected) {
    projected = 0.0f;
    AnalysedPicture picture;
    if (!FindPicture(picture) || !WarpAuthorized()) return 0.0f;
    // All endpoints are inside the inverse-search bracket, including the four rotated taps.
    float dx = max(video_picture_uv.x - shown.x, shown.x - video_picture_uv.z);
    if (dx > INVERSE_REACH * (picture.area.z - picture.area.x) + pixel.x) return 0.0f;
    const float2 offset[4] = {
        float2(-0.375f, -0.125f), float2(0.125f, -0.375f),
        float2(0.375f, 0.125f), float2(-0.125f, 0.375f)
    };
    float sum = 0.0f;
    [loop] for (int i = 0; i < 4; ++i) {
        float2 at = shown + offset[i] * pixel;
        float2 ignored;
        float2 uv = SourcePlaceKnown(at, eye, 0.0f, ignored, picture);
        float weight = ProjectedArea(uv, pixel);
        [branch] if (weight > 0.0f) {
            float taken;
            projected += weight * SceneColour(VideoTexel(uv), taken).rgb;
        }
        sum += weight;
    }
    projected *= 0.25f;
    return 0.25f * sum;
}
