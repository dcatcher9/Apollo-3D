// Has the scene been cut? Most of the picture finds no similar piece near the same place in the
// picture before, clearly more than in the last third of a second, and its colours have changed as
// clearly. Only the past is looked at, so the answer costs no delay.
//
//   picture_main   the picture on about 48 x 27 points and its colours (6 x 6 x 6 boxes)
//   match_main     one group per shift of up to five points: what the shifted picture before leaves
//   decide_main    both signs against the past; then this picture becomes the picture before
#include "include/depth_field.hlsl"

StructuredBuffer<float> ModelInput : register(t0);          // three colour planes, as the network gets them
StructuredBuffer<float4> Now : register(t1);
StructuredBuffer<float4> Before : register(t2);

RWStructuredBuffer<DepthFieldState> State : register(u0);
RWStructuredBuffer<float4> NowOut : register(u1);
RWStructuredBuffer<uint> Colours : register(u2);            // this picture's 216 boxes, then those of the picture before
RWStructuredBuffer<uint> Rest : register(u3);               // per point the smallest rest over all shifts
RWStructuredBuffer<float4> BeforeOut : register(u4);

static const uint COLOUR_BOXES = 216u;
static const uint POINT_LIMIT = 1365u;
static const uint NO_REST = 0x7f7fffffu;
static const float3 INPUT_MEAN = float3(123.675f, 116.28f, 103.53f);
static const float3 INPUT_SPREAD = float3(58.395f, 57.12f, 57.375f);

groupshared float3 small_points[64];

[numthreads(8, 8, 1)]
void picture_main(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
    uint2 points = 2u * cut_cells;
    bool inside = all(id.xy < points);
    float3 mean = 0.0f;
    if (inside) {
        uint2 begin = id.xy * cells / points;
        uint2 end = max((id.xy + 1u) * cells / points, begin + 1u);
        uint plane = field_cells.x * field_cells.y;
        float count = 0.0f;
        [loop] for (uint y = begin.y; y < end.y; y += 2u) {
            [loop] for (uint x = begin.x; x < end.x; x += 2u) {
                uint cell = (field_origin.y + y) * field_cells.x + field_origin.x + x;
                mean += float3(ModelInput[cell], ModelInput[cell + plane], ModelInput[cell + 2u * plane]);
                count += 1.0f;
            }
        }
        mean = clamp(mean / count * INPUT_SPREAD + INPUT_MEAN, 0.0f, 255.0f);
        uint3 box = min((uint3)(mean * (6.0f / 256.0f)), 5u);
        InterlockedAdd(Colours[box.r * 36u + box.g * 6u + box.b], 1u);
    }
    small_points[index] = mean;
    GroupMemoryBarrierWithGroupSync();
    if (inside && all((id.xy & 1u) == 0u)) {
        uint point_index = (id.y >> 1) * cut_cells.x + (id.x >> 1);
        NowOut[point_index] = float4(0.25f * (small_points[index] + small_points[index + 1u] +
                                              small_points[index + 8u] + small_points[index + 9u]), 0.0f);
    }
}

groupshared float3 first[POINT_LIMIT];
groupshared float3 second[POINT_LIMIT];

uint At(int2 place) {
    int2 inside = clamp(place, 0, (int2)cut_cells - 1);
    return (uint)inside.y * cut_cells.x + (uint)inside.x;
}

int2 Place(uint index) {
    return int2(index % cut_cells.x, index / cut_cells.x);
}

float3 RowSum(uint index) {
    int2 place = Place(index);
    float3 sum = 0.0f;
    [unroll] for (int k = -2; k <= 2; ++k) sum += first[At(place + int2(k, 0))];
    return sum;
}

float3 ColumnMean(uint index) {
    int2 place = Place(index);
    float3 sum = 0.0f;
    [unroll] for (int k = -2; k <= 2; ++k) sum += second[At(place + int2(0, k))];
    return sum / 25.0f;
}

#define EACH_POINT(i) [loop] for (uint i = thread; i < count; i += 256u)

[numthreads(256, 1, 1)]
void match_main(uint thread : SV_GroupIndex, uint3 group : SV_GroupID) {
    uint count = min(cut_cells.x * cut_cells.y, POINT_LIMIT);
    int2 shift = (int2)group.xy - 5;
    EACH_POINT(a) first[a] = Now[a].rgb - Before[At(Place(a) + shift)].rgb;
    GroupMemoryBarrierWithGroupSync();
    EACH_POINT(b) second[b] = RowSum(b);
    GroupMemoryBarrierWithGroupSync();
    // A change that a whole neighbourhood shares is mostly light, so it counts a quarter.
    EACH_POINT(c) {
        float3 mean = ColumnMean(c);
        first[c] = float3(dot(abs(first[c] - mean), 1.0f / 3.0f), dot(abs(mean), 0.25f / 3.0f), 0.0f);
    }
    GroupMemoryBarrierWithGroupSync();
    EACH_POINT(d) second[d] = RowSum(d);
    GroupMemoryBarrierWithGroupSync();
    EACH_POINT(e) InterlockedMin(Rest[e], asuint(ColumnMean(e).x + first[e].y));
}

[numthreads(256, 1, 1)]
void decide_main(uint thread : SV_GroupIndex) {
    uint count = min(cut_cells.x * cut_cells.y, POINT_LIMIT);
    EACH_POINT(a) first[a] = Now[a].rgb;
    GroupMemoryBarrierWithGroupSync();
    EACH_POINT(b) second[b] = RowSum(b);
    GroupMemoryBarrierWithGroupSync();
    EACH_POINT(c) first[c] = float3(dot(abs(first[c] - ColumnMean(c)), 1.0f / 3.0f), 0.0f, 0.0f);
    GroupMemoryBarrierWithGroupSync();
    EACH_POINT(d) second[d] = RowSum(d);
    GroupMemoryBarrierWithGroupSync();

    // Every point's rest against the picture's own contrast there. Points with more contrast say more.
    float3 part = 0.0f;
    EACH_POINT(e) {
        float contrast = ColumnMean(e).x;
        float weight = clamp(contrast, 1.0f, 12.0f);
        part += float3(asfloat(Rest[e]) / (contrast + 3.0f) * weight, weight,
                       dot(abs(Now[e].rgb - BeforeOut[e].rgb), 1.0f / 3.0f));
        BeforeOut[e] = Now[e];
        Rest[e] = NO_REST;
    }
    float colours = 0.0f;
    if (thread < COLOUR_BOXES) {
        uint now = Colours[thread];
        colours = abs((float)now - (float)Colours[COLOUR_BOXES + thread]);
        Colours[COLOUR_BOXES + thread] = now;
        Colours[thread] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    first[thread] = part;
    second[thread] = float3(colours, 0.0f, 0.0f);
    GroupMemoryBarrierWithGroupSync();
    if (thread != 0u) return;

    float3 sum = 0.0f;
    float changed = 0.0f;
    [loop] for (uint f = 0u; f < 256u; ++f) {
        sum += first[f];
        changed += second[f].x;
    }
    float no_match = sum.x / max(sum.y, 1.0e-6f);
    float colour_change = 0.5f * changed / (4.0f * (float)count);
    float picture_change = sum.z / (float)count;

    // A rejected observation left scratch pictures and depth behind. Never match against them.
    bool begun = State[0].authorised == V2_CONTRACT_TAG && State[0].tag == V2_CONTRACT_TAG && State[0].pictures != 0u;
    uint2 last = uint2(State[0].clock_low, State[0].clock_high);
    float elapsed = 0.0f;
    if (begun && (clock.y > last.y || (clock.y == last.y && clock.x > last.x))) {
        uint low = clock.x - last.x;
        uint high = clock.y - last.y - (clock.x < last.x ? 1u : 0u);
        elapsed = min((float)low * 1.0e-6f + (float)high * 4294.967296f, 1.0e4f);
    }
    float fade = exp(-elapsed / 0.3f);
    float no_match_held = begun ? State[0].no_match_held * fade : 0.0f;
    float colour_change_held = begun ? State[0].colour_change_held * fade : 0.0f;
    bool cut = !begun || (no_match > 0.3f && no_match > 1.5f * max(no_match_held, 0.08f) &&
                          colour_change > 1.5f * max(colour_change_held, 0.05f) && picture_change > 5.0f);
    State[0].fresh = cut ? 1u : 0u;
    State[0].restart = cut ? 1u : 0u;
    State[0].elapsed = elapsed;
    State[0].no_match = begun ? no_match : 0.0f;
    State[0].colour_change = begun ? colour_change : 0.0f;
    State[0].picture_change = begun ? picture_change : 0.0f;
    State[0].no_match_held = begun ? max(no_match, no_match_held) : 0.0f;
    State[0].colour_change_held = begun ? max(colour_change, colour_change_held) : 0.0f;
}
