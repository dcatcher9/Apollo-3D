// Subtitles, titles and logos are the picture's own letters, cut out with their mask and laid over
// the finished scene, each text at one depth. The scene itself is not changed by them.
//
// This is the draw's side of src/host_sbs/text_groups.h. Where a picture has no text, and where
// nothing of this is bound, everything reads as zero and the functions here leave the picture as it
// is. Needs SourceColor and LinearSampler of sbs_reprojection_v2_common.hlsl, which includes this
// file.
#ifndef HOST_SBS_LETTERS_HLSL
#define HOST_SBS_LETTERS_HLSL

cbuffer HostSbsSubtitleRender : register(b3) {
    uint4 subtitle_render_control; // enabled, color mode, analysis generation lo/hi
    uint4 subtitle_render_source;  // exact analysis source left/top/width/height
};

// One texel of the map stands for this many pixels of the analysed picture in each direction.
#define LETTER_MAP_STEP 2u
// The low bits of a map texel are the text's number plus one, the high bits put nearer texts first.
#define LETTER_MAP_NUMBER 0xffffu

Texture2D<uint> LetterMap : register(t8);              // the text seen here, left eye above the right one
Texture2D<float> LetterInk : register(t9);             // how much of a pixel is letter, with a soft edge
Texture2D<float4> LetterBehind : register(t10);        // the picture behind letters, times its alpha
StructuredBuffer<float4> LetterShift : register(t11);  // one text's way in pixels, left eye xy, right eye zw

float2 LetterSourceSize() {
    uint2 size;
    SourceColor.GetDimensions(size.x, size.y);
    return (float2)size;
}

// The source's colour at a place of the source. Where letters stood it is what lies around them;
// `taken` tells how much of the sample that is.
float4 SceneColour(float2 at, out float taken) {
    float4 colour = SourceColor.SampleLevel(LinearSampler, at, 0.0f);
    taken = 0.0f;
    [branch] if (subtitle_render_control.x == 1u) {
        float2 local = (at * LetterSourceSize() - (float2)subtitle_render_source.xy) / (float2)subtitle_render_source.zw;
        if (all(local >= 0.0f) && all(local <= 1.0f)) {
            float4 behind = LetterBehind.SampleLevel(LinearSampler, local, 0.0f);
            taken = behind.a;
            if (taken > 0.0f) colour.rgb = lerp(colour.rgb, behind.rgb / taken, taken);
        }
    }
    return colour;
}

// How much of this output place is letter in this eye, and the letter's own colour.
float LetterCover(float2 shown, float eye_sign, out float3 colour) {
    float cover = 0.0f;
    colour = 0.0f;
    [branch] if (subtitle_render_control.x == 1u) {
        float2 size = LetterSourceSize();
        float2 corner = (float2)subtitle_render_source.xy, extent = (float2)subtitle_render_source.zw;
        float2 local = shown * size - corner;
        uint2 texel = (uint2)max(local, 0.0f) / LETTER_MAP_STEP;
        if (eye_sign > 0.0f) texel.y += (subtitle_render_source.w + LETTER_MAP_STEP - 1u) / LETTER_MAP_STEP;
        uint number = all(local >= 0.0f) && all(local < extent) ? LetterMap[texel] & LETTER_MAP_NUMBER : 0u;
        [branch] if (number != 0u) {
            float4 shift = LetterShift[number - 1u];
            float2 from = local - (eye_sign > 0.0f ? shift.zw : shift.xy);
            // A letter that the picture's side cuts off ends there.
            bool visible = !HasVideoPicture() || (all(from + corner >= video_picture_uv.xy * size + 0.5f) &&
                                                   all(from + corner <= video_picture_uv.zw * size - 0.5f));
            if (visible && all(from >= 0.0f) && all(from <= extent)) {
                colour = SourceColor.SampleLevel(LinearSampler, (from + corner) / size, 0.0f).rgb;
                cover = LetterInk.SampleLevel(LinearSampler, from / extent, 0.0f);
            }
        }
    }
    return cover;
}

#endif
