// Scene colour only. Keep the inverse map used by geometry diagnostics and letter placement.
// A null t12 (flat, Focus, or unavailable) reads as zero and selects the base sample.
#include "include/scene_depth.hlsl"
Texture2D<float4> Evidence : register(t12); // L/R break risk, source detail, shared row support

// Both the evidence taps and the extra scene sample stay within the picture.
// Clamp to pixel centres so bilinear filtering cannot pick up an adjacent window.
float2 SoftEdgeSource(float2 at) {
    float2 result = saturate(at);
    if (HasVideoPicture()) {
        result = VideoTexel(at);
    } else if (video_roi_active != 0.0f) {
        float2 inset = 0.5f / LetterSourceSize();
        result = clamp(at, video_roi_source_uv.xy + inset, video_roi_source_uv.zw - inset);
    }
    return result;
}

static const float SOFT_EDGE_FULL_RISK = 0.035f;

float SoftEdgeSpan() {
    return 0.005f * SceneDepth(ParallaxState[0].in_front + ParallaxState[0].behind) * ParallaxState[0].page;
}

float EdgeRisk(float2 uv, float eye, float lod) {
    float2 risk = Evidence.SampleLevel(LinearSampler, uv, lod).xy;
    return eye > 0.0f ? risk.y : risk.x;
}

// The omitted part of a blurred edge can lie anywhere between the old background
// and foreground positions. Seek support along that strip. Skip empty blocks first.
float SoftEdgeCoverage(float2 shown, float eye, float amount) {
    float2 span = float2(-eye * amount, 0.0f);
    [branch] if (EdgeRisk(shown + 0.47f * span, eye, 6.0f) <= 0.0f) return 0.0f;

    float risk = 0.0f;
    float2 dx = float2(0.19f * amount, 0.0f);
    [unroll] for (int j = 0; j < 3; ++j) {
        float2 pos = shown + span * float(j) * 0.47f;
        float peak = max(EdgeRisk(pos, eye, 3.45f), 0.88f * EdgeRisk(pos, eye, 4.16f));
        float joint = min(EdgeRisk(pos - dx, eye, 3.53f), EdgeRisk(pos + dx, eye, 3.53f));
        risk = max(risk, 0.58f * peak + 0.42f * joint);
    }
    float active = smoothstep(0.003f, SOFT_EDGE_FULL_RISK, risk * 1.8f);
    [branch] if (active <= 0.0f) return 0.0f;

    // Either eye can see the horizontal break. Each still requires its own support above.
    span.x = clamp(span.x, -0.035f, 0.035f);
    float2 centre = shown + 0.12f * span;
    // A short aligned break is enough. Averaging it with empty parts of the strip
    // made support disappear as a curved outline crossed between taps.
    float stripe = 0.0f;
    [unroll] for (int a = -4; a <= 4; ++a) {
        stripe = max(stripe, Evidence.SampleLevel(LinearSampler, centre + span * float(a), 5.74f).w);
    }
    return active * smoothstep(0.0001f, 0.00058f, stripe);
}

// The depth boundary can sit well inside the photographed colour transition. Estimate
// one local surface from a disk of eye shifts at the expected foreground. Use a smooth
// preference for nearer samples instead of selecting the maximum or averaging in the far side.
float2 SoftEdgeOrigin(float2 shown, float eye, AnalysedPicture picture, float amount, float rear) {
    float2 size = float2(picture.content.zw - picture.content.xy);
    float full = size.x * amount;
    float2 centre = shown + float2(eye * (rear + 0.91f * amount), 0.0f);
    // Limit the lateral reach to the displacement. At small settings a fixed disk
    // reaches too far along a curved surface and moves its outline as it turns.
    float2 radius = float2(min(40.0f, 0.75f * full), 36.0f) / size;
    float weighted = 0.0f, weights = 0.0f;
    // With smaller gaps, favour a broader part of the supporting surface.
    float nearWeight = lerp(0.24f, 0.32f, smoothstep(20.0f, 50.0f, full));
    const int count = 32;
    [unroll] for (int j = 0; j < count; ++j) {
        float f = (float(j) + 0.5f) / count;
        float angle = float(j) * 2.39996323f;
        float2 offset = sqrt(f) * float2(cos(angle), sin(angle));
        float2 at = clamp(centre + offset * radius, 0.5f / size, 1.0f - 0.5f / size);
        // EyeShifts includes the model's padding. ShownRows and evidence do not.
        if (video_roi_active != 0.0f) at = (float2(picture.content.xy) + at * size) / float2(picture.field);
        at.y = 0.5f * at.y + (eye > 0.0f ? 0.5f : 0.0f);
        float shift = EyeShifts.SampleLevel(LinearSampler, at, 0.0f) * size.x;
        float weight = exp2(clamp((shift - rear * size.x - full) * nearWeight - f * 2.5f, -70.0f, 60.0f));
        weighted += weight * shift;
        weights += weight;
    }
    float2 q = shown + float2(eye * (weighted / weights) / size.x, 0.0f);
    q.y += ShownRows.SampleLevel(LinearSampler, saturate(q) * size / (4.0f * float2(picture.row_grid)), 0.0f);
    return saturate(q);
}

float CoarseDetail(float2 uv) {
    return Evidence.SampleLevel(LinearSampler, uv, 5.15f).z;
}

float SoftSource(float2 uv) {
    float small = Evidence.SampleLevel(LinearSampler, uv, 3.1f).z;
    float large = Evidence.SampleLevel(LinearSampler, uv, 4.1f).z;
    return 1.0f - smoothstep(0.001f, 0.008f, 0.52f * small + 0.48f * large);
}

// Check the whole footprint, including the neighbouring rows. Anchor confidence to the
// continuous span, not to a base lookup that can switch sides between two adjacent rows.
float SoftFootprint(float2 first, float2 last, float eye, float2 size) {
    float2 mid = 0.5f * (last + first);
    float2 dx = float2(eye * 11.0f / size.x, 0.0f);
    float2 dy = float2(0.0f, 11.0f / size.y);
    float inner = max(CoarseDetail(first), max(CoarseDetail(mid), CoarseDetail(last)));
    float outer = max(CoarseDetail(first - dx), CoarseDetail(last + dx));
    float across = max(CoarseDetail(mid - dy), CoarseDetail(mid + dy));
    float ends = max(max(CoarseDetail(first + dy), CoarseDetail(first - dy)),
                     max(CoarseDetail(last + dy), CoarseDetail(last - dy)));
    float signal = max(max(inner, 0.72f * outer), max(across, 0.84f * ends));
    return 1.0f - smoothstep(0.001f, 0.0018f, signal);
}

// The optional near-surface sample, as native source UV and blend amount.
float3 SoftEdgeTap(float2 shown, float eye, float2 base) {
    AnalysedPicture picture;
    if (!WarpAuthorized() || !FindPicture(picture)) return 0.0f;
    // Work in the analysed picture just like a whole frame. Leave its outer collar alone.
    float2 extent = picture.area.zw - picture.area.xy;
    float2 cells = float2(picture.content.zw - picture.content.xy);
    [branch] if (video_roi_active != 0.0f &&
        (any(min(shown, base) < picture.area.xy) || any(max(shown, base) > picture.area.zw))) return 0.0f;
    shown = (shown - picture.area.xy) / extent;
    float amount = SoftEdgeSpan();
    // Reconstruct the support of a soft horizontal edge on the same
    // vertical lattice for its opacity and its foreground displacement.
    float pitch = 1.0f / ceil(cells.y / 8.0f);
    float row = shown.y / pitch;
    float2 lo = float2(shown.x, floor(row) * pitch);
    float2 hi = min(lo + float2(0.0f, pitch), 1.0f);
    float blendRow = frac(row);
    float coverage = lerp(SoftEdgeCoverage(lo, eye, amount), SoftEdgeCoverage(hi, eye, amount), blendRow);
    [branch] if (coverage <= 0.0f) return 0.0f;
    float rear = -0.005f * ParallaxState[0].behind * ParallaxState[0].page;
    float2 q = lerp(SoftEdgeOrigin(lo, eye, picture, amount, rear),
                    SoftEdgeOrigin(hi, eye, picture, amount, rear), blendRow);
    float2 first = float2(shown.x + eye * rear, q.y);
    float2 last = first + float2(eye * amount, 0.0f);
    // At a frame boundary clamped samples cannot corroborate the other side.
    float room = min(min(first.x, 1.0f - first.x), min(last.x, 1.0f - last.x));
    coverage *= smoothstep(0.0f, 0.5f * amount, room);
    float soft = SoftSource(q) * min(SoftSource(0.5f * (q + first)), SoftSource(first));
    float confidence = min(soft, SoftFootprint(first, last, eye, cells));
    // A pixel can already contain two samples at an occlusion. Its centre alone
    // cannot tell whether this blend is redundant.
    // Both samples respect removed text. Blend native colours, never two coordinates
    // across the occlusion. The final letter overlay is applied exactly once.
    float blend = coverage * confidence;
    [branch] if (blend <= 0.0f) return 0.0f;
    float2 at = picture.area.xy + q * extent;
    if (HasVideoPicture() && !InVideo(at)) return 0.0f;
    return float3(SoftEdgeSource(at), blend);
}

float3 RestoreSoftEdge(float2 shown, float eye, float2 base, float3 colour) {
    float3 tap = SoftEdgeTap(shown, eye, base);
    [branch] if (tap.z <= 0.0f) return colour;
    float taken;
    return lerp(colour, SceneColour(tap.xy, taken).rgb, tap.z);
}
