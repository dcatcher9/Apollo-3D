// SPDX-License-Identifier: GPL-3.0-only
// This pass runs only on the submitted game's text rows. Both outputs belong to the
// same matched capture, including while a newer game frame is being analysed.
Texture2D<float4> Picture : register(t0);
Texture2D<uint> Visible : register(t1);
Texture2D<float4> Coverage : register(t2);
Texture2D<float4> Before : register(t3);
SamplerState LinearClamp : register(s0);
cbuffer Layer : register(b6) {
    float4 rect;
    uint top, first, endRow, haveBefore;
    float white;
    uint linearCapture;
    float2 fit;
    uint4 region; // left, top, right, bottom in desktop pixels
};

struct Pair {
    float4 scene : SV_Target0;
    float4 ink : SV_Target1;
    uint backgroundKind : SV_Target2; // dump only: 0 unchanged, 1 estimated, 2 native, 3 unresolved
};

float4 Glyph(int2 p) {
    float2 uv = (p + 0.5f - rect.xy) * rect.zw;
    if (p.y < int(first) || p.y >= int(endRow) || any(uv < 0) || any(uv >= 1)) return 0;
    return Coverage.SampleLevel(LinearClamp, uv, 0);
}

float3 CaptureColour(float3 code) {
    if (!linearCapture) return code;
    return white * ((code <= 0.04045f) ? code / 12.92f : pow((code + 0.055f) / 1.055f, 2.4f));
}

bool Marked(int2 p) {
    return Visible.Load(int3(p.x - int(region.x), p.y - int(top), 0)) != 0;
}

// Find clean samples past the stroke and its AA edge. Prefer nearby samples, always
// from this picture. Cached sprites and flattened blits may have no pre-draw surface.
bool Inside(int2 p) {
    float2 uv = (p + 0.5f - rect.xy) * rect.zw;
    return all(p >= int2(region.xy)) && all(p < int2(region.zw)) && all(uv >= 0) && all(uv < 1);
}

// Weight by squared pixel distance, including the longer diagonal steps.
void AddBackground(int2 p, int2 q, inout float4 sum) {
    float3 rgb = Picture.Load(int3(q, 0)).rgb;
    float2 delta = float2(q - p);
    if (all(isfinite(rgb))) sum += float4(rgb, 1) / dot(delta, delta);
}

void GatherBackground(int2 p, int begin, int last, inout float4 sum) {
    static const int2 directions[8] = {
        int2(-1,0), int2(1,0), int2(0,-1), int2(0,1),
        int2(-1,-1), int2(1,-1), int2(-1,1), int2(1,1)
    };
    [loop] for (int ray = 0; ray < 8; ++ray) {
        int2 stepUV = directions[ray];
        [loop] for (int i = begin; i <= last; ++i) {
            int2 q = p + i * stepUV;
            if (!Inside(q) || !Inside(q + stepUV)) break;
            if (Glyph(q).a > 0.01f || Glyph(q + stepUV).a > 0.01f) continue;
            AddBackground(p, q, sum);
            break;
        }
    }
}

float4 EstimateBackground(int2 p) {
    float4 sum = 0;
    // Adapt to the actual stroke. A thin stroke never pulls in distant colours.
    // Only interiors still enclosed by ink search the next ring.
    GatherBackground(p, 1, 16, sum);
    if (sum.a == 0) GatherBackground(p, 17, 32, sum);
    if (sum.a == 0) GatherBackground(p, 33, 64, sum);
    if (sum.a == 0) {
        // Dense glyphs can cover every ray. The rows just beyond the helper's
        // complete band contain none of this dialogue. Never cross the client.
        int2 above = int2(p.x, int(first) - 1);
        int2 below = int2(p.x, int(endRow));
        if (Inside(above)) AddBackground(p, above, sum);
        if (Inside(below)) AddBackground(p, below, sum);
    }
    return sum;
}

Pair main_ps(float4 position : SV_Position) {
    int2 p = int2(position.xy);
    float4 src = Picture.Load(int3(p,0));
    Pair o;
    o.scene = src;
    o.ink = 0;
    o.backgroundKind = 0;
    if (!Inside(p)) return o;
    float4 fg = Glyph(p);
    if (fg.a <= 0) return o;
    // Include the one-pixel antialias fringe only next to confirmed ink.
    if (!Marked(p) && (fg.a >= 38.0f / 255.0f ||
        !(Marked(p + int2(-1,0)) || Marked(p + int2(1,0)) ||
          Marked(p + int2(0,-1)) || Marked(p + int2(0,1))))) return o;

    float3 bg = 0;
    if (!all(isfinite(src.rgb))) { o.backgroundKind = 3; return o; }
    if (haveBefore) {
        float4 prior = Before.Load(int3(p - int2(rect.xy),0));
        float3 candidate = CaptureColour(prior.rgb);
        float3 projected = CaptureColour(fg.rgb + (1.0f - fg.a) * prior.rgb);
        if (prior.a > 0.99f && all(abs(projected - src.rgb) < 0.035f * white)) {
            bg = candidate;
            o.backgroundKind = 2;
        }
    }
    if (!o.backgroundKind) {
        float4 sum = EstimateBackground(p);
        if (sum.a <= 0 || !all(isfinite(sum))) { o.backgroundKind = 3; return o; }
        bg = sum.rgb / sum.a;
        o.backgroundKind = 1;
    }

    // Derive premultiplied colour from the actual frame. Increase opacity as needed
    // at high-contrast edges so subtracting the background cannot create dark halos.
    float3 minimum = (bg - src.rgb) / max(bg, 0.0001f);
    float a = saturate(max(fg.a, max(minimum.r, max(minimum.g,minimum.b))));
    o.scene.rgb = bg;
    o.ink = float4(src.rgb - bg * (1.0f-a), a);
    return o;
}
