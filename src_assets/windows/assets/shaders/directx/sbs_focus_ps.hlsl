// The ordinary draw with one matched person matte for both eyes and a blurred background.
#include "include/sbs_focus_matte.hlsl"
#include "include/common.hlsl"

Texture2D<float4> Background : register(t7);

// RVM predicts an additive RGB residual for pixels that still contain the
// original background. Keep the source unchanged at full coverage.
float3 ForegroundResidual(uint2 p, float3 guide) {
    uint2 size = max(fitted, 160u);
    p = min(p, fitted - 1);
    uint i = p.y * size.x + p.x;
    uint n = size.x * size.y;
    float3 slope = float3(Coefficients[i + 2*n], Coefficients[i + 3*n], Coefficients[i + 4*n]);
    float3 offset = float3(Coefficients[i + 5*n], Coefficients[i + 6*n], Coefficients[i + 7*n]);
    return slope * guide + offset;
}

// The optional R8_UINT target records the decision made by this very draw.
float4 main_ps(PS_INPUT input, out uint text_route : SV_Target1) : SV_Target0 {
    text_route = 0u;
    const float4 black = float4(0, 0, 0, 1);
    float2 shown;
    float eye_sign;
    if (!PackedToSource(input.TexCoord, shown, eye_sign)) return black;
    // Letters lie over the finished scene, in Focus as everywhere.
    float3 letter;
    float cover = LetterCover(shown, eye_sign, letter);
    [branch] if (cover >= 1.0) {
        text_route = 3u;
        return float4(letter, 1);
    }
    float2 uv = SourcePlace(shown, eye_sign);
    float2 local = saturate(uv);
    if (video_roi_active != 0) {
        if (!VideoRoiRectValid() || any(uv < video_roi_source_uv.xy) || any(uv >= video_roi_source_uv.zw))
            return black;
        uint w, h;
        SourceColor.GetDimensions(w, h);
        float2 inset = 0.5 / float2(w, h);
        uv = clamp(uv, video_roi_source_uv.xy + inset, video_roi_source_uv.zw - inset);
        local = (uv - video_roi_source_uv.xy) / (video_roi_source_uv.zw - video_roi_source_uv.xy);
    }
    float taken;
    float3 rgb = SceneColour(saturate(uv), taken).rgb;
    // Ink that is too small to be laid over the scene as a text stays sharp where it is.
    text_route = taken > 0 ? 0u : FocusTextRoute(uv);
    [branch] if (text_route == 3u) return float4(lerp(rgb, letter, cover), 1);
    if (cover >= 0.5) text_route = 3u;
    // RVM's final guided-filter layer, evaluated at the original source UV. Only
    // the guide is display-referred. Preserve scRGB range in the opaque output.
    float2 p = max(0, local * fitted - 0.5);
    uint2 base = uint2(p);
    float2 f = frac(p);
    float2 ab = lerp(lerp(Coeff(base), Coeff(base + uint2(1, 0)), f.x),
                     lerp(Coeff(base + uint2(0, 1)), Coeff(base + 1), f.x), f.y);
    float alpha = PersonAlpha(rgb, ab);
    float4 blurred = Background.SampleLevel(LinearSampler, local, 0);
    // Where the filter sees only the person, keep the original source colour.
    if (blurred.a < 0.0001 || alpha >= 1.0) return float4(lerp(rgb, letter, cover), 1);
    float3 bg = blurred.rgb / blurred.a;
    if (color_space == 0) bg = DepthLinearToSrgb(bg);
    [branch] if (alpha > 0) {
        float3 guide = DepthColorToSrgb(rgb, color_space);
        float3 delta = lerp(lerp(ForegroundResidual(base, guide), ForegroundResidual(base + uint2(1, 0), guide), f.x),
                            lerp(ForegroundResidual(base + uint2(0, 1), guide), ForegroundResidual(base + 1, guide), f.x), f.y);
        float3 corrected = saturate(guide + delta);
        if (color_space == 0) {
            delta = corrected - guide;
        } else {
            // Undo only the guide's scale for the residual. The original
            // negative scRGB components and highlight range stay intact.
            float3 positive = max(rgb, 0);
            float scale = color_space == 2 ? max(1 + dot(positive, float3(0.2126, 0.7152, 0.0722)),
                                                 max(positive.r, max(positive.g, positive.b))) : 1;
            delta = (RemoveSRGBCurve(corrected) - RemoveSRGBCurve(guide)) * scale;
        }
        rgb += delta * (1 - smoothstep(0.95, 1.0, alpha));
    }
    return float4(lerp(lerp(bg, rgb, alpha), letter, cover), 1);
}
