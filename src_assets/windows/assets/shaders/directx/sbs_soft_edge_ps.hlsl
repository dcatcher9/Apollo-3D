// Evidence for the analysed picture, in picture-local UVs. The inverse lookup is
// expensive. Only the prepass compares neighbouring rows. The draw reads their filtered
// support and, for a small part of the picture, a second sample from the foreground.
#define main_ps ordinary_ps
#include "include/sbs_reprojection_v2_common.hlsl"
#undef main_ps
#include "include/depth_color.hlsl"

// Layout of sdr_color_transform_t, also used by the colour converter at b1.
// Estimate broad contrast relative to desktop white. The depth guide compresses
// highlights, which otherwise makes two different light backgrounds look alike.
cbuffer EdgeDisplay : register(b1) {
    uint edge_target_bt2020;
    uint edge_source_is_hdr;
    float edge_white_scrgb;
    uint edge_target_is_hdr;
};

float3 EdgeReference(float3 c) {
    if (subtitle_render_control.y != 2u) return DepthColorToSrgb(c, subtitle_render_control.y);
    float white = edge_white_scrgb > 0.0f ? edge_white_scrgb : 203.0f / 80.0f;
    // Keep contrast above white visible to the detail check instead of saturating every highlight.
    float3 relative = c / white;
    return DepthLinearToSrgb(relative) + 0.25f * max(relative - 1.0f, 0.0f);
}

// Use this reference for edge decisions only. SceneColour stays in the source
// transfer domain, including negative and above-white values on the scRGB path.
float3 GuideColour(float2 at) {
    float3 c = SourceColor.SampleLevel(LinearSampler, SoftEdgeSource(at), 0.0f).rgb;
    return EdgeReference(c);
}

float Peak(float3 c) {
    return max(abs(c.r), max(abs(c.g), abs(c.b)));
}

float FloorChannel(float3 c) {
    return min(c.r, min(c.g, c.b));
}

// Protect sharp details, including faint glints in deep shadow. The wider test catches
// a bright ramp between two sample locations even when neither has a sharp local edge.
// Require a raised floor across all channels so a narrow coloured highlight can still move.
float Detail(float2 uv, float2 stepUV, float width) {
    float2 dx = float2(stepUV.x, 0.0f);
    float2 dy = float2(0.0f, stepUV.y);
    float3 c = GuideColour(uv);
    float3 l = GuideColour(uv - dx), r = GuideColour(uv + dx);
    float3 t = GuideColour(uv - dy), b = GuideColour(uv + dy);
    float slope = max(Peak(l - r), Peak(t - b));
    float bend = max(Peak(l + r - 2.0f * c), Peak(t + b - 2.0f * c));
    float relative = clamp(0.4f / (Peak(c) + 0.025f), 1.0f, 4.0f);
    float2 fine = saturate(float2(4.0f * slope, 6.0f * bend) * relative);
    fine *= fine;
    fine *= fine;

    float2 across = float2(10.0f / width, 0.0f);
    float3 a = GuideColour(uv - across), z = GuideColour(uv + across);
    float contrast = smoothstep(0.03f, 0.095f, Peak(a - z));
    float bright = smoothstep(0.64f, 0.73f, max(FloorChannel(a), FloorChannel(z)));
    // Reject fine structure crossing the row at a second scale, even on pale fabric.
    float3 up = GuideColour(uv - dy * 2.0f), down = GuideColour(uv + dy * 2.0f);
    float wideBend = Peak(up + down - 2.0f * c);
    fine.x += 0.18f * smoothstep(0.045f, 0.095f, wideBend);
    // At least one channel must also be genuinely bright. A pale midtone on its
    // own can otherwise cut off the repair halfway down a blurred contour.
    bright *= smoothstep(0.78f, 0.86f, max(Peak(a), Peak(z)));
    return fine.x + 0.065f * contrast * bright + 2.8f * fine.y;
}

// Require a visible jump between rows, substantially larger than the change along one row.
// Reject foreground texture and disagreement in the background beyond the two possible edges.
float BreakRisk(float2 shown, float eye, float2 size, float full) {
    float2 dy = float2(0.0f, 13.0f / size.y);
    float2 a = SourcePlace(shown - dy, eye);
    float2 b = SourcePlace(shown + dy, eye);
    float jump = abs(a.x - b.x) * size.x;
    [branch] if (jump <= 0.67f * max(full, 10.0f)) return 0.0f;
    float3 ca = GuideColour(a), cb = GuideColour(b);
    float visible = smoothstep(0.67f, 0.97f, jump / max(full, 10.0f)) *
                    smoothstep(0.034f, 0.112f, Peak(ca - cb));
    [branch] if (visible <= 0.0f) return 0.0f;

    float2 dx = float2(7.0f / size.x, 0.0f);
    float2 l = SourcePlace(shown - dx, eye);
    float2 r = SourcePlace(shown + dx, eye);
    float shear = abs((r.x - l.x) * size.x - 14.0f);
    float flat = 1.0f - smoothstep(0.22f, 0.88f, shear / jump);
    [branch] if (flat <= 0.0f) return 0.0f;

    bool top = (a.x - b.x) * eye < 0.0f;
    float2 background = top ? a : b;
    float2 surface = top ? b : a;
    float2 outwards = float2(0.0f, (top ? -15.0f : 15.0f) / size.y);
    float2 span = float2(surface.x - background.x, 0.0f);
    float2 pt = background + outwards;
    float3 bg = GuideColour(pt);
    float3 b1 = GuideColour(pt + 0.33f * span);
    float3 b2 = GuideColour(pt + 0.67f * span);
    float3 b3 = GuideColour(pt + span);
    float error = max(Peak(b1 - bg), max(Peak(b2 - bg), Peak(b3 - bg)));
    error = max(error, Peak(GuideColour(pt + outwards + span) - GuideColour(pt + outwards)));
    float reliable = 1.0f - smoothstep(0.054f, 0.131f, error);

    float light = Peak(bg);
    float rim = Peak(top ? cb : ca);
    float interior = Peak(GuideColour(surface - 0.9f * outwards));
    float contrast = max(abs(rim - light) / (rim + light + 0.02f),
                         abs(interior - light) / (interior + light + 0.02f));
    // Dark ramps offer too little colour evidence for a second lookup. A distant
    // glint can otherwise appear twice. Require usable signal on both sides.
    float lit = smoothstep(0.18f, 0.31f, min(light, rim));
    return lit * visible * flat * reliable * (1.0f - smoothstep(0.235f, 0.435f, contrast));
}

// A sloped silhouette can span the wide probe above. Confirm a narrow break at three
// points on the same row. A derivative alone misses breaks on the boundary of a quad.
float RowJump(float2 shown, float2 dy, float eye, float width, float full) {
    float2 a = SourcePlace(shown - dy, eye);
    float2 b = SourcePlace(shown + dy, eye);
    float amount = abs(a.x - b.x) * width / max(full, 10.0f);
    [branch] if (amount <= 0.25f) return 0.0f;
    return smoothstep(0.25f, 0.54f, amount) * smoothstep(0.010f, 0.043f, Peak(GuideColour(a) - GuideColour(b)));
}

float RowSupport(float2 uv, float eye, float2 size, float full) {
    float2 dy = float2(0.0f, 1.78f / size.y);
    // Bound the search radius, never the actual eye shift.
    full = min(full, 53.0f);
    float2 dx = float2(0.226f * max(30.0f, full) / size.x, 0.0f);
    float middle = RowJump(uv, dy, eye, size.x, full);
    [branch] if (middle < 0.001f) return 0.0f;
    return min(middle, min(RowJump(uv - dx, dy, eye, size.x, full),
                           RowJump(uv + dx, dy, eye, size.x, full)));
}

float4 main_ps(PS_INPUT input) : SV_TARGET {
    AnalysedPicture picture;
    if (!WarpAuthorized() || !FindPicture(picture)) return 0.0f;
    float2 cells = float2(picture.content.zw - picture.content.xy);
    float full = cells.x * SoftEdgeSpan();
    if (full <= 0.0f) return 0.0f;
    // SourcePlace and GuideColour use full source UVs. Count steps in active field cells.
    float2 extent = picture.area.zw - picture.area.xy;
    float2 uv = picture.area.xy + input.TexCoord * extent;
    float2 size = cells / extent;
    // Keep the fine contrast measurement within one cell as the video shrinks.
    float detail = Detail(uv, min(2.0f / LetterSourceSize(), 0.5f / size), size.x);
    // Coincidence must hold at the same point in the same eye before mip averaging.
    float2 risk = float2(BreakRisk(uv, -1.0f, size, full), BreakRisk(uv, 1.0f, size, full));
    [branch] if (all(risk <= 0.0f)) return float4(0.0f, 0.0f, detail, 0.0f);
    float2 aligned = float2(RowSupport(uv, -1.0f, size, full), RowSupport(uv, 1.0f, size, full));
    float2 seen = aligned * smoothstep(0.0f, SOFT_EDGE_FULL_RISK, risk);
    return float4(risk, detail, max(seen.x, seen.y));
}
