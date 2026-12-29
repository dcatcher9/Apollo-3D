// Place of everything up and down: near things are drawn a little taller, each about its own
// middle, and what lies around gives way softly. One equation on every fourth cell, n in rows. Its
// tremble is taken out as that of the sideways place is, in depth_field_pull_cs.hlsl.
//
//   pool_main    firmness and wanted growth, mean over 4 x 4 cells; a rim of four rows moves along
//   links_main   the equation: right, down, tie, 1 / sum, and its right side
//   rows_main    the way back: which row of the picture an output row shows
#include "include/depth_field_warp.hlsl"

Texture2D<float2> Pooled : register(t3);
Texture2D<float> Growth : register(t4);                     // n
SamplerState Linear : register(s0);

RWTexture2D<float2> PooledOut : register(u0);
RWTexture2D<float4> LinksOut : register(u1);
RWTexture2D<float> Output : register(u2);

static const float REACH = 300.0f / 4.0f;

[numthreads(8, 8, 1)]
void pool_main(uint3 id : SV_DispatchThreadID) {
    int2 begin = 4 * (int2)id.xy;
    if (any(begin >= (int2)cells)) return;
    int2 end = min(begin + 4, (int2)cells);
    float far_shift = DepthFieldFarShift(State[0].page);
    float top = FirmnessTop();
    float2 sum = 0.0f;
    float count = 0.0f;
    [unroll] for (int i = 0; i < 4; ++i) {
        int x = begin.x + i;
        if (x < end.x) {
            // Rows of this block and four beyond it on either side.
            float rows[12];
            [unroll] for (int j = 0; j < 12; ++j) rows[j] = Widened(int2(x, begin.y - 4 + j));
            float core = rows[4];
            [unroll] for (int c = 3; c < 9; ++c) core = max(core, rows[c]);
            [unroll] for (int k = 0; k < 4; ++k) {
                float most = core;
                [unroll] for (int r = 0; r < 12; ++r) {
                    if (r >= k && r <= k + 8) most = max(most, rows[r]);
                }
                if (begin.y + k < end.y) {
                    float nearness = Nearness(most, far_shift);
                    float firm = Firmness(nearness, top);
                    sum += float2(firm, firm * GROWTH * nearness);
                    count += 1.0f;
                }
            }
        }
    }
    PooledOut[id.xy] = sum / max(count, 1.0f);
}

[numthreads(8, 8, 1)]
void links_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 p = (int2)id.xy;
    bool has_right = p.x + 1 < (int)size.x, has_down = p.y + 1 < (int)size.y;
    float2 here = Pooled[p], left = Pooled[p - int2(1, 0)], above = Pooled[p - int2(0, 1)];
    float2 right = Pooled[p + int2(1, 0)], below = Pooled[p + int2(0, 1)];
    float4 k;
    k.x = has_right ? 0.5f * (here.x + right.x) : 0.0f;
    k.y = has_down ? 0.5f * (here.x + below.x) : 0.0f;
    k.z = here.x / (REACH * REACH);
    float back = p.x > 0 ? 0.5f * (here.x + left.x) : 0.0f;
    float up = p.y > 0 ? 0.5f * (here.x + above.x) : 0.0f;
    k.w = 1.0f / max(k.x + k.y + k.z + back + up, 1.0e-12f);
    LinksOut[p] = k;
    // One link of this grid is four rows long.
    Output[p] = (p.y > 0 ? 2.0f * (here.y + above.y) : 0.0f) - (has_down ? 2.0f * (here.y + below.y) : 0.0f);
}

// Output row r shows row v with v + n(v) = r. n changes by far less than one row per row, so a few
// repetitions settle it. Published as v - r in shares of the height.
[numthreads(8, 8, 1)]
void rows_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    float2 place = ((float2)id.xy + 0.5f) / (float2)size;
    float row = 4.0f * (float)id.y + 1.5f;
    float shown = row;
    [unroll] for (uint i = 0u; i < 5u; ++i) {
        float at = (clamp(shown, 0.0f, (float)cells.y - 1.0f) + 0.5f) / (4.0f * (float)size.y);
        shown = row - Growth.SampleLevel(Linear, float2(place.x, at), 0.0f);
    }
    Output[id.xy] = (clamp(shown, 0.0f, (float)cells.y - 1.0f) - clamp(row, 0.0f, (float)cells.y - 1.0f)) / (float)cells.y;
}
