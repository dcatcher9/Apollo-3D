// The network's depth without its tremble, and the range it is shown in.
//
//   picture_main    a small grey picture, mean over tiles of 4 x 4 cells
//   structure_main  how much structure it has in every 32 x 32 cells, and how much of that is new
//                   against the small picture that the kept depth belongs to: neither another
//                   light nor film grain is
//   change_main     how much the depth has changed, signed mean over tiles of 8 x 8 cells, and
//                   which share of the picture's structure is new there
//   calm_main       where the picture stands still the depth follows slowly (0.4 s). Where the
//                   picture has moved on or the depth changes much it follows at once, so a face
//                   takes its relief along, and so does a single place where both have changed: a
//                   moving outline leaves nothing behind. A weak change of the depth is mostly
//                   tremble and counts for less than its share. The kept picture follows with the
//                   depth. At a cut both are simply taken
//   tails_main      counts every third cell of the calmed depth; black points say nothing about a scene
//   state_main      far end, scale and page from the farthest and nearest twentieth, over one second
#include "include/depth_field.hlsl"

StructuredBuffer<float> RawDepth : register(t0);            // the network's answer, nearer = larger, field positions
StructuredBuffer<float> ModelInput : register(t1);
StructuredBuffer<DepthFieldState> State : register(t2);
Texture2D<float> KeptIn : register(t3);
Texture2D<float2> Change : register(t4);                    // of the depth; share of the picture's structure that is new
Texture2D<float2> Picture : register(t5);                   // the small picture; what it has more than the kept one
Texture2D<float2> Structure : register(t6);                 // variance of both
StructuredBuffer<float> PictureKept : register(t7);
SamplerState Linear : register(s0);

RWTexture2D<float> Output : register(u0);                   // the kept depth
RWStructuredBuffer<uint> Tails : register(u1);              // counts, sums inside the boxes, looked at, numbers
RWStructuredBuffer<DepthFieldState> StateOut : register(u2);
RWTexture2D<float2> Tiles : register(u3);
RWStructuredBuffer<float> PictureKeptOut : register(u4);    // the small picture that the kept depth belongs to

static const float DEPTH_LIMIT = 50.0f;                     // the largest answer ever seen is 15
static const uint BOXES = 2048u;
static const float BOXES_PER_UNIT = 40.0f;
static const float BOX_STEPS = 1024.0f;
static const float LEAST_SCALE = 2.5f;
static const float FULL_CHANGE = 0.16f;                     // of the scale: from here on the depth follows at once
static const float PICTURE_CHANGE = 3.0f;                   // of 255: more is a change, twice as much a full one
static const float SAME_PICTURE = 0.4f;                     // as long as no larger share of the structure is new
static const float OTHER_PICTURE = 0.8f;                    // from here on the depth follows at once
static const float SURROUNDINGS = 0.4f;                     // weight of the structure around beside a place's own
static const float LEAST_STRUCTURE = 0.5f;                  // of 255: less is none
static const float GRAIN = 1.75f;                            // of 255: film grain left in the small picture, at most
static const float MOST_GAIN = 3.0f;                        // by which another light makes a picture stronger or weaker
static const float3 GREY = float3(0.299f, 0.587f, 0.114f);
static const float3 INPUT_MEAN = float3(123.675f, 116.28f, 103.53f);
static const float3 INPUT_SPREAD = float3(58.395f, 57.12f, 57.375f);

uint FieldIndex(uint2 cell) {
    return (field_origin.y + cell.y) * field_cells.x + field_origin.x + cell.x;
}

uint2 SmallPicture() {
    return (cells + 3u) / 4u;
}

uint SmallIndex(uint2 tile) {
    return tile.y * SmallPicture().x + tile.x;
}

// A point that is no number keeps the value it had.
float Clean(float raw, float kept) {
    return DepthFieldNumber(raw) ? clamp(raw, 0.0f, DEPTH_LIMIT) : kept;
}

// Signed means, so that film grain cancels out while an outline that moves on does not.
[numthreads(8, 8, 1)]
void picture_main(uint3 id : SV_DispatchThreadID) {
    uint2 begin = 4u * id.xy;
    if (any(begin >= cells)) return;
    uint2 end = min(begin + 4u, cells);
    uint plane = field_cells.x * field_cells.y;
    float3 sum = 0.0f;
    [loop] for (uint y = begin.y; y < end.y; ++y) {
        [loop] for (uint x = begin.x; x < end.x; ++x) {
            uint index = FieldIndex(uint2(x, y));
            sum += float3(ModelInput[index], ModelInput[index + plane], ModelInput[index + 2u * plane]);
        }
    }
    uint2 part = end - begin;
    float now = dot(sum * INPUT_SPREAD, GREY) / (float)(part.x * part.y);
    Tiles[id.xy] = float2(now, now - PictureKept[SmallIndex(id.xy)]);
}

groupshared float3 seen[64];                                // now, kept, 1 inside the picture

// The structure at one tile, and what is new of it once the kept picture has been given today's light.
float2 Rest(uint tile, float2 mean, float gain) {
    float2 rest = seen[tile].xy - mean;
    return float2(rest.x, rest.x - gain * rest.y);
}

[numthreads(8, 8, 1)]
void structure_main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint thread : SV_GroupIndex) {
    float2 small = Picture[id.xy];
    seen[thread] = all(id.xy < SmallPicture()) ? float3(small.x, small.x - small.y, 1.0f) : 0.0f;
    GroupMemoryBarrierWithGroupSync();
    if (thread != 0u) return;
    float3 sum = 0.0f;
    [loop] for (uint i = 0u; i < 64u; ++i) sum += seen[i];
    float2 mean = sum.xy / sum.z, products = 0.0f;
    [loop] for (uint j = 0u; j < 64u; ++j) {
        float2 rest = seen[j].xy - mean;
        products += seen[j].z * rest * rest.y;
    }
    float gain = clamp(products.x / max(products.y, 1.0e-6f), 1.0f / MOST_GAIN, MOST_GAIN);

    // Grain is a matter of each tile alone, while whatever moves goes on from one tile to the next.
    float2 variance = 0.0f, joint = 0.0f;
    float pairs = 0.0f;
    [loop] for (uint k = 0u; k < 64u; ++k) {
        float2 rest = Rest(k, mean, gain);
        variance += seen[k].z * rest * rest;
        [unroll] for (uint way = 0u; way < 2u; ++way) {     // to the right, down
            if (way == 0u ? (k & 7u) == 7u : k >= 56u) continue;
            uint next = k + (way == 0u ? 1u : 8u);
            joint += seen[k].z * seen[next].z * rest * Rest(next, mean, gain);
            pairs += seen[k].z * seen[next].z;
        }
    }
    variance /= sum.z;
    float2 alone = clamp(variance - joint / max(pairs, 1.0f), 0.0f, GRAIN * GRAIN);
    Tiles[group.xy] = max(variance - 1.5f * alone, 0.0f);   // half as much again: it is only an estimate
}

[numthreads(8, 8, 1)]
void change_main(uint3 id : SV_DispatchThreadID) {
    uint2 begin = 8u * id.xy;
    if (any(begin >= cells)) return;
    uint2 end = min(begin + 8u, cells);
    float sum = 0.0f;
    [loop] for (uint y = begin.y; y < end.y; ++y) {
        [loop] for (uint x = begin.x; x < end.x; ++x) {
            float kept = KeptIn[uint2(x, y)];
            sum += Clean(RawDepth[FieldIndex(uint2(x, y))], kept) - kept;
        }
    }
    uint2 part = end - begin;

    // A cheek has hardly any structure of its own, so it moves with what is around it.
    float2 tiles = (float2)((cells + 31u) / 32u);
    float2 place = ((float2)begin + 4.0f) / 32.0f;
    float2 structure = 0.0f;
    [unroll] for (int j = -2; j <= 2; ++j) {
        [unroll] for (int i = -2; i <= 2; ++i) structure += Structure.SampleLevel(Linear, (place + float2(i, j)) / tiles, 0.0f);
    }
    structure = SURROUNDINGS / 25.0f * structure + Structure.SampleLevel(Linear, place / tiles, 0.0f);
    float least = LEAST_STRUCTURE * LEAST_STRUCTURE;
    float share = sqrt(max(structure.y - least, 0.0f) / max(structure.x, least));
    Tiles[id.xy] = float2(abs(sum) / (float)(part.x * part.y), saturate((share - SAME_PICTURE) / (OTHER_PICTURE - SAME_PICTURE)));
}

groupshared float2 around[9];
groupshared float weights[64];

float Calm(uint3 id, uint3 local) {
    if (any(id.xy >= cells)) return 0.0f;
    float kept = State[0].authorised == V2_CONTRACT_TAG ? Output[id.xy] : 0.0f;
    float raw = Clean(RawDepth[FieldIndex(id.xy)], kept);
    float follow = 1.0f;
    if (State[0].fresh == 0u) {
        float2 place = ((float2)local.xy + 0.5f) / 8.0f + 0.5f;
        uint2 low = (uint2)place;
        float2 part = place - (float2)low;
        uint corner = low.y * 3u + low.x;
        float2 change = lerp(lerp(around[corner], around[corner + 1u], part.x),
                             lerp(around[corner + 3u], around[corner + 4u], part.x), part.y);
        float full = FULL_CHANGE * State[0].scale;
        float slow = 1.0f - exp(-State[0].elapsed / 0.4f);
        follow = lerp(slow, 1.0f, max(DepthFieldStep(0.0f, full, change.x), change.y));

        float picture = abs(Picture.SampleLevel(Linear, ((float2)id.xy + 0.5f) / (4.0f * (float2)SmallPicture()), 0.0f).y);
        // Opposite edges can move inside a single 8 x 8 region and cancel
        // under interpolation. Keep the evidence from this cell's own tile.
        picture = max(picture, abs(Picture[id.xy / 4u].y));
        float here = saturate(picture / PICTURE_CHANGE - 1.0f) * DepthFieldStep(0.0f, full, abs(raw - kept));
        follow = max(follow, lerp(slow, 1.0f, here));
        raw = lerp(kept, raw, follow);
    }
    Output[id.xy] = raw;
    return follow;
}

[numthreads(8, 8, 1)]
void calm_main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint index : SV_GroupIndex) {
    int2 tiles = (int2)((cells + 7u) / 8u);
    if (index < 9u) {
        // For this tile and the eight around it: the depth's change over 3 x 3 tiles, the picture's.
        int2 tile = clamp((int2)group.xy + int2(index % 3u, index / 3u) - 1, 0, tiles - 1);
        float sum = 0.0f, count = 0.0f;
        [unroll] for (int j = -1; j <= 1; ++j) {
            [unroll] for (int i = -1; i <= 1; ++i) {
                int2 other = tile + int2(i, j);
                if (all(other >= 0) && all(other < tiles)) {
                    sum += Change[other].x;
                    count += 1.0f;
                }
            }
        }
        around[index] = float2(sum / count, Change[tile].y);
    }
    GroupMemoryBarrierWithGroupSync();
    // One grey sample represents all sixteen depths. If a narrow outline moves
    // inside the tile and comes straight back, the retained picture must have
    // followed the changed cells even when its top-left cell was stationary.
    weights[index] = Calm(id, local);
    GroupMemoryBarrierWithGroupSync();
    if (all(id.xy < cells) && all(id.xy % 4u == 0u)) {
        float follow = 0.0f;
        [unroll] for (uint y = 0u; y < 4u; ++y) {
            [unroll] for (uint x = 0u; x < 4u; ++x) follow = max(follow, weights[index + 8u * y + x]);
        }
        uint2 tile = id.xy / 4u;
        uint small = SmallIndex(tile);
        float now = Picture[tile].x, before = PictureKeptOut[small];
        PictureKeptOut[small] = follow < 1.0f && DepthFieldNumber(before) ? lerp(before, now, follow) : now;
    }
}

groupshared uint group_looked_at;
groupshared uint group_numbers;

[numthreads(8, 8, 1)]
void tails_main(uint3 id : SV_DispatchThreadID, uint thread : SV_GroupIndex) {
    if (thread == 0u) {
        group_looked_at = 0u;
        group_numbers = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    uint2 cell = 3u * id.xy;
    if (all(cell < cells)) {
        uint index = FieldIndex(cell);
        uint plane = field_cells.x * field_cells.y;
        InterlockedAdd(group_looked_at, 1u);
        if (DepthFieldNumber(RawDepth[index])) InterlockedAdd(group_numbers, 1u);
        float3 colour = float3(ModelInput[index], ModelInput[index + plane], ModelInput[index + 2u * plane]);
        colour = colour * INPUT_SPREAD + INPUT_MEAN;
        if (any(colour > 5.0f)) {
            float place = KeptIn[cell] * BOXES_PER_UNIT;
            uint box = min((uint)place, BOXES - 1u);
            InterlockedAdd(Tails[box], 1u);
            InterlockedAdd(Tails[BOXES + box], (uint)(frac(place) * BOX_STEPS));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (thread == 0u && group_looked_at != 0u) {
        InterlockedAdd(Tails[2u * BOXES], group_looked_at);
        InterlockedAdd(Tails[2u * BOXES + 1u], group_numbers);
    }
}

#define OWN_BOXES 8u
groupshared uint own_count[256];
groupshared uint count_before[256];
groupshared float2 own_tails[256];
groupshared uint total;

[numthreads(256, 1, 1)]
void state_main(uint thread : SV_GroupIndex) {
    uint counts[OWN_BOXES];
    float means[OWN_BOXES];
    uint own = 0u;
    [unroll] for (uint a = 0u; a < OWN_BOXES; ++a) {
        uint box = thread * OWN_BOXES + a;
        counts[a] = Tails[box];
        means[a] = ((float)box + ((float)Tails[BOXES + box] / (float)max(counts[a], 1u) + 0.5f) / BOX_STEPS) / BOXES_PER_UNIT;
        own += counts[a];
        Tails[box] = 0u;
        Tails[BOXES + box] = 0u;
    }
    own_count[thread] = own;
    GroupMemoryBarrierWithGroupSync();
    if (thread == 0u) {
        uint before = 0u;
        [loop] for (uint i = 0u; i < 256u; ++i) {
            count_before[i] = before;
            before += own_count[i];
        }
        total = before;
    }
    GroupMemoryBarrierWithGroupSync();
    uint most = max(total / 20u, 1u);
    uint below = count_before[thread];
    float2 tails = 0.0f;
    [unroll] for (uint b = 0u; b < OWN_BOXES; ++b) {
        uint above = total - below - counts[b];
        tails += means[b] * float2(min(counts[b], most - min(below, most)), min(counts[b], most - min(above, most)));
        below += counts[b];
    }
    own_tails[thread] = tails;
    GroupMemoryBarrierWithGroupSync();
    if (thread != 0u) return;

    uint looked_at = Tails[2u * BOXES];
    uint numbers = Tails[2u * BOXES + 1u];
    Tails[2u * BOXES] = 0u;
    Tails[2u * BOXES + 1u] = 0u;
    DepthFieldState state = StateOut[0];
    bool begun = state.tag == V2_CONTRACT_TAG && state.pictures != 0u;
    float finite_share = (float)numbers / (float)max(looked_at, 1u);
    state.finite_share = finite_share;
    state.tag = V2_CONTRACT_TAG;
    if (looked_at == 0u || finite_share < 0.5f) {
        // Publish the rejection for health and reuse, without committing a new camera or clock.
        state.authorised = 0u;
        if (!begun) state.scale = LEAST_SCALE;
        StateOut[0] = state;
        return;
    }
    if (total != 0u) {
        float2 sum = 0.0f;
        [loop] for (uint j = 0u; j < 256u; ++j) sum += own_tails[j];
        float far_tail = sum.x / (float)most;
        float near_tail = sum.y / (float)most;

        // A scene keeps its scale, only the range between its ends counts by its root: nearer
        // things may come nearer. A page of text or a flat drawing goes back to the screen.
        float far_end = max(far_tail, 0.0f);
        float scale = max(sqrt(4.0f * max(near_tail - far_end, 0.0f)), LEAST_SCALE);
        float page = max(saturate((1.5f - far_tail) / 0.5f), saturate((near_tail - far_tail - 1.5f) / 1.5f));
        // The first picture that shows anything after black ones is a beginning as well.
        bool first = state.fresh != 0u || !begun || state.near_tail == 0.0f;
        float share = 1.0f - exp(-state.elapsed);
        state.far_end = first ? far_end : lerp(state.far_end, far_end, share);
        state.scale = first ? scale : lerp(state.scale, scale, share);
        state.page = first ? page : lerp(state.page, page, share);
        state.far_tail = far_tail;
        state.near_tail = near_tail;
    } else if (!begun || state.authorised != V2_CONTRACT_TAG) {
        state.far_end = 0.0f;
        state.scale = LEAST_SCALE;
        state.page = 0.0f;
        state.far_tail = 0.0f;
        state.near_tail = 0.0f;
    }
    state.authorised = V2_CONTRACT_TAG;
    state.cuts = (begun ? state.cuts : 0u) + state.fresh;
    state.pictures = min(begun ? state.pictures : 0u, 0xfffffffdu) + 1u;
    state.clock_low = clock.x;
    state.clock_high = clock.y;
    StateOut[0] = state;
}
