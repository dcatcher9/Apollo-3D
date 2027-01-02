// Dump-only views of the draw's own lookup.
//
// Keep these entry points out of the production renderer root. They are compiled lazily after a
// Dump 3D request, so a missing or invalid diagnostic shader can never disable live streaming.
#include "include/sbs_reprojection_v2_common.hlsl"

// The scene's place in the source, across and down. R32G32_FLOAT keeps places beside the picture.
float2 mapping_ps(PS_INPUT input) : SV_TARGET {
    float2 size = ProjectionPixel(input);
    float3 projected;
    float2 shown;
    float eye_sign;
    if (!PackedToSource(input.TexCoord, shown, eye_sign)) {
        return 0.0f;
    }
    float2 base = SourcePlace(shown, eye_sign);
    // Mixed exterior pixels have two origins. Keep the dominant one here
    // and expose the actual projected share in mask_ps.
    [branch] if (HasVideoPicture() && !InVideo(shown)) {
        return VideoCoverage(shown, eye_sign, size, projected) >= 0.5f ? VideoTexel(base) : shown;
    }
    return base;
}

// Evaluation only. These return sample locations and weights, never the
// rendered colour. Keep the centre map independent for geometry checks.
float4 scene_tap(PS_INPUT input, int kind) {
    float2 shown, size, base, coverage;
    float eye, filterWeight, detail;
    float4 rows;
    if (!SceneFootprint(input, shown, eye, size, base, coverage, filterWeight, detail, rows)) return 0.0f;
    if (HasVideoPicture() && !InVideo(shown)) return 0.0f;
    if (kind == 2) return float4(SoftEdgeTap(shown, eye, base), 0.0f);
    AnalysedPicture grid;
    if (!WarpAuthorized() || !FindPicture(grid)) return 0.0f;
    if (kind == 9) {
        if (detail <= 0.0f) return 0.0f;
        float2 dimensions = LetterSourceSize();
        float2 cell = floor(base * dimensions - 0.5f);
        if (!InteriorSupport(cell, dimensions)) return 0.0f;
        return float4(base, detail, 0.0f);
    }

    // The bilinear centre contributes the remainder after all other taps. The
    // separate soft-edge blend is applied last, as in the production draw.
    float share = 1.0f - filterWeight;
    float adjustY = 0.0f;
    int side = kind;
    if (kind >= 3) {
        [branch] if (filterWeight <= 0.0f) return 0.0f;
        RowSample pair[2];
        int j = (kind - 3) / 3;
        float w = RowPair(shown, eye, size, rows, base, grid, pair);
        share = filterWeight * (j == 0 ? 1.0f - w : w);
        side = (kind - 3) % 3 - 1;
        shown = pair[j].tap;
        base = pair[j].at;
        coverage = pair[j].coverage;
        adjustY = pair[j].adjustY;
        if (side < 0) {
            base.y += adjustY;
            if (HasVideoPicture()) base = VideoTexel(base);
            float weight = share * saturate(1.0f - (coverage.x + coverage.y) / size.x);
            return float4(saturate(base), weight, 0.0f);
        }
    }
    float width = coverage[clamp(side, 0, 1)];
    [branch] if (width <= 0.0f || share <= 0.0f) return 0.0f;
    float3 sampleTap = SideTap(shown, eye, size.x, side, width, adjustY);
    return float4(sampleTap.xy, share * sampleTap.z, 0.0f);
}

float4 left_tap_ps(PS_INPUT input) : SV_TARGET { return scene_tap(input, 0); }
float4 right_tap_ps(PS_INPUT input) : SV_TARGET { return scene_tap(input, 1); }
float4 soft_tap_ps(PS_INPUT input) : SV_TARGET { return scene_tap(input, 2); }
float4 upper_center_ps(PS_INPUT input) : SV_TARGET { return scene_tap(input, 3); }
float4 upper_left_ps(PS_INPUT input) : SV_TARGET { return scene_tap(input, 4); }
float4 upper_right_ps(PS_INPUT input) : SV_TARGET { return scene_tap(input, 5); }
float4 lower_center_ps(PS_INPUT input) : SV_TARGET { return scene_tap(input, 6); }
float4 lower_left_ps(PS_INPUT input) : SV_TARGET { return scene_tap(input, 7); }
float4 lower_right_ps(PS_INPUT input) : SV_TARGET { return scene_tap(input, 8); }
float4 cubic_tap_ps(PS_INPUT input) : SV_TARGET { return scene_tap(input, 9); }

// Red marks places beside the picture. Green is letter. Blue is exterior video coverage.
float4 mask_ps(PS_INPUT input) : SV_TARGET {
    float2 size = ProjectionPixel(input);
    float3 projected;
    float2 shown;
    float eye_sign;
    if (!PackedToSource(input.TexCoord, shown, eye_sign)) {
        return float4(0.0f, 0.0f, 0.0f, 1.0f);
    }
    float2 source = SourcePlace(shown, eye_sign);
    [branch] if (HasVideoPicture() && !InVideo(shown)) {
        return float4(0.0f, 0.0f, VideoCoverage(shown, eye_sign, size, projected), 1.0f);
    }
    float source_x = source.x;
    float beside = (source_x < 0.0f || source_x > 1.0f) ? 1.0f : 0.0f;
    float3 letter;
    return float4(beside, LetterCover(shown, eye_sign, letter), 0.0f, 1.0f);
}
