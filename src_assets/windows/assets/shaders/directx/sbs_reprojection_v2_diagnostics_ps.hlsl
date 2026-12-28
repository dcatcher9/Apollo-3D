// Dump-only views of the draw's own lookup.
//
// Keep these entry points out of the production renderer root. They are compiled lazily after a
// Dump 3D request, so a missing or invalid diagnostic shader can never disable live streaming.
#include "include/sbs_reprojection_v2_common.hlsl"

// The scene's place in the source, across and down. R32G32_FLOAT keeps places beside the picture.
float2 mapping_ps(PS_INPUT input) : SV_TARGET {
    float2 shown;
    float eye_sign;
    if (!PackedToSource(input.TexCoord, shown, eye_sign)) {
        return 0.0f;
    }
    return SourcePlace(shown, eye_sign);
}

// Red marks places beside the picture, where the draw repeats its edge. Green is letter.
float4 mask_ps(PS_INPUT input) : SV_TARGET {
    float2 shown;
    float eye_sign;
    if (!PackedToSource(input.TexCoord, shown, eye_sign)) {
        return float4(0.0f, 0.0f, 0.0f, 1.0f);
    }
    float source_x = SourcePlace(shown, eye_sign).x;
    float beside = (source_x < 0.0f || source_x > 1.0f) ? 1.0f : 0.0f;
    float3 letter;
    return float4(beside, LetterCover(shown, eye_sign, letter), 0.0f, 1.0f);
}
