// The network's depth without its tremble, and the range it is shown in.
//
// The kept depth belongs to a picture, and a small copy of that picture is kept with it. Where the
// picture still is the same, the depth follows slowly (0.4 s). Where it is another one, or where
// the depth changes much, it follows at once, so a face takes its relief along.
//
//   picture_main    tiles of 4 x 4 cells: grey, what it has more than the kept one, change of the depth
//   structure_main  how alike both pictures are in every 32 x 32 cells
//   change_main     on every eighth cell: how much speaks for another scene, 1 is enough
//   calm_main       the kept depth and the kept picture follow by that much
//   tails_main      counts every fourth cell of the calmed depth; black points say nothing about a scene
//   state_main      far end, scale and page from the farthest and nearest twentieth, over one second
#include "include/depth_field.hlsl"

StructuredBuffer<float> RawDepth : register(t0);            // the network's answer, nearer = larger, field positions
StructuredBuffer<float> ModelInput : register(t1);
StructuredBuffer<DepthFieldState> State : register(t2);
Texture2D<float> KeptIn : register(t3);
Texture2D<float> Change : register(t4);
Texture2D<float4> Picture : register(t5);                   // grey, more than the kept one; change of the depth: mean, largest
Texture2D<float4> Structure : register(t6);                 // of the picture, of the kept one, shared by both
StructuredBuffer<float> PictureKept : register(t7);
SamplerState Linear : register(s0);

RWTexture2D<float> Output : register(u0);                   // the kept depth
RWStructuredBuffer<uint> Tails : register(u1);              // counts, sums inside the boxes, looked at, numbers
RWStructuredBuffer<DepthFieldState> StateOut : register(u2);
RWTexture2D<float4> Tiles : register(u3);
RWStructuredBuffer<float> PictureKeptOut : register(u4);

static const float DEPTH_LIMIT = 50.0f;                     // the largest answer ever seen is 15
static const uint BOXES = 2048u;
static const float BOXES_PER_UNIT = 40.0f;
static const float BOX_STEPS = 1024.0f;
static const float LEAST_SCALE = 2.5f;
static const float FULL_CHANGE = 0.2f;                      // of the scale: so much change of the depth is enough by itself,
static const float OTHER_PICTURE = 0.4f;                    // and so much less than fully alike
static const float FAINT = 5.0f;                            // of 255, squared: weaker structure says little,
static const float STRONG = 400.0f;                         // stronger one no more than this
static const float GRAIN = 25.0f;                           // and up to this what a tile has for itself may be grain
static const float SURROUNDINGS = 0.4f;                     // weight of the structure around beside a place's own
static const float PICTURE_CHANGE = 3.0f;                   // of 255: more is a change at a single place, twice as much a full one
static const float BLACK = 5.0f;                            // of 255: a bar or a black picture, where nothing is seen
static const float BESIDE_BLACK = 0.001f;                   // weight of a tile where a bar may end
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

float3 Colour(uint index) {
    uint plane = field_cells.x * field_cells.y;
    return float3(ModelInput[index], ModelInput[index + plane], ModelInput[index + 2u * plane]) * INPUT_SPREAD + INPUT_MEAN;
}

// A point that is no number keeps the value it had.
float Clean(float raw, float kept) {
    return DepthFieldNumber(raw) ? clamp(raw, 0.0f, DEPTH_LIMIT) : kept;
}

[numthreads(8, 8, 1)]
void picture_main(uint3 id : SV_DispatchThreadID) {
    uint2 begin = 4u * id.xy;
    if (any(begin >= cells)) return;
    uint2 end = min(begin + 4u, cells), part = end - begin;
    float grey = 0.0f, change = 0.0f, most = 0.0f;
    [loop] for (uint y = begin.y; y < end.y; ++y) {
        [loop] for (uint x = begin.x; x < end.x; ++x) {
            uint index = FieldIndex(uint2(x, y));
            grey += dot(Colour(index), GREY);
            float kept = KeptIn[uint2(x, y)], more = Clean(RawDepth[index], kept) - kept;
            change += more;
            most = max(most, abs(more));
        }
    }
    float count = (float)(part.x * part.y);
    grey /= count;
    Tiles[id.xy] = float4(grey, grey - PictureKept[SmallIndex(id.xy)], change / count, most);
}

static const int2 CROSS[5] = {int2(0, 0), int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1)};

// In both pictures.
bool Black(int2 tile) {
    float2 grey = Picture[tile].xy;
    return max(grey.x, grey.x - grey.y) <= BLACK;
}

// Each tile is multiplied with the ones beside it: a picture goes on from one tile to the next, while
// grain is every tile's own and drops out. What a tile has for itself counts only beyond what grain
// can be: then it is a fine texture. The mean light drops out as well, and black tiles do not count:
// a film's bar stands still. It may end inside a tile, so the ones beside black tiles say something
// only where there is nothing else, as in letters on black.
[numthreads(8, 8, 1)]
void structure_main(uint3 id : SV_DispatchThreadID) {
    if (any(32u * id.xy >= cells)) return;
    float3 seen[64], sum = 0.0f;                            // now, kept, weight
    [unroll] for (uint i = 0u; i < 64u; ++i) {
        int2 tile = 8 * (int2)id.xy + int2(i % 8u, i / 8u);
        bool edge = false;
        [unroll] for (uint n = 1u; n < 5u; ++n) edge = edge || Black(clamp(tile + CROSS[n], 0, (int2)SmallPicture() - 1));
        float2 grey = Picture[tile].xy;
        seen[i] = float3(grey.x, grey.x - grey.y, Black(tile) ? 0.0f : edge ? BESIDE_BLACK : 1.0f);
        sum += seen[i].z * float3(seen[i].xy, 1.0f);
    }
    float2 mean = sum.xy / max(sum.z, 1e-9f);
    float4 joint = 0.0f;                                    // now, kept, both; pairs
    float3 whole = 0.0f;
    [unroll] for (uint k = 0u; k < 64u; ++k) {
        float2 here = seen[k].xy - mean;
        whole += seen[k].z * float3(here * here, here.x * here.y);
        [unroll] for (uint way = 0u; way < 2u; ++way) {     // to the right, down
            if (way == 0u ? k % 8u == 7u : k >= 56u) continue;
            float3 next = seen[k + (way == 0u ? 1u : 8u)];
            float2 beside = next.xy - mean;
            joint += seen[k].z * next.z * float4(here * beside, 0.5f * dot(here, beside.yx), 1.0f);
        }
    }
    joint /= max(joint.w, 1e-9f);
    float3 alone = whole / max(sum.z, 1e-9f) - joint.xyz;
    float3 products = joint.xyz + (1.0f - GRAIN / max(max(alone.x, alone.y), GRAIN)) * alone;
    products.xy = max(products.xy, 0.0f);
    float most = sqrt(products.x * products.y);             // both cannot share more than each has
    products.z = clamp(products.z, -most, most);
    // A subtitle that stands still does not hold back all that moves around it.
    Tiles[id.xy] = float4(products / (1.0f + most / STRONG), 0.0f);
}

[numthreads(8, 8, 1)]
void change_main(uint3 id : SV_DispatchThreadID) {
    if (any(8u * id.xy >= cells)) return;
    // Signed mean over 24 x 24 cells: an outline that only trembles comes and goes in it.
    float depth = 0.0f;
    [unroll] for (int v = -1; v <= 1; ++v) {
        [unroll] for (int u = -1; u <= 1; ++u) depth += Picture.SampleLevel(Linear, (2.0f * (float2)((int2)id.xy + int2(u, v)) + 1.0f) / (float2)SmallPicture(), 0.0f).z;
    }
    // A cheek has hardly any structure of its own, so it moves with what is around it.
    float2 blocks = (float2)((cells + 31u) / 32u), place = ((float2)id.xy + 0.5f) / 4.0f;
    float3 around = 0.0f;
    [unroll] for (int j = -2; j <= 2; ++j) {
        [unroll] for (int i = -2; i <= 2; ++i) around += Structure.SampleLevel(Linear, (place + float2(i, j)) / blocks, 0.0f).xyz;
    }
    float3 structure = Structure.SampleLevel(Linear, place / blocks, 0.0f).xyz + SURROUNDINGS / 25.0f * around + FAINT;
    float alike = structure.z / sqrt(structure.x * structure.y);
    Tiles[id.xy] = abs(depth) / (9.0f * FULL_CHANGE * State[0].scale) + max(1.0f - alike, 0.0f) / OTHER_PICTURE;
}

// The sixteen depths of a tile and their grey value follow by one weight: none of them is left behind
// without the picture that says so.
[numthreads(8, 8, 1)]
void calm_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= cells)) return;
    int2 tile = (int2)(id.xy / 4u);
    float4 small = Picture[tile];
    float kept = State[0].authorised == V2_CONTRACT_TAG ? Output[id.xy] : 0.0f, follow = 1.0f;
    if (State[0].fresh == 0u) {
        float change = Change.SampleLevel(Linear, (4.0f * (float2)tile + 2.0f) / (8.0f * (float2)((cells + 7u) / 8u)), 0.0f);
        // A single place where both have changed: an outline that moves on leaves nothing behind.
        float picture = 0.0f;
        [unroll] for (uint i = 0u; i < 5u; ++i) picture = max(picture, abs(Picture[clamp(tile + CROSS[i], 0, (int2)SmallPicture() - 1)].y));
        float here = saturate(picture / PICTURE_CHANGE - 1.0f) * DepthFieldStep(0.0f, FULL_CHANGE * State[0].scale, small.w);
        // Weak changes are mostly tremble and count for less than their share.
        follow = lerp(1.0f - exp(-State[0].elapsed / 0.4f), 1.0f, max(DepthFieldStep(0.0f, 1.0f, change), here));
    }
    Output[id.xy] = lerp(kept, Clean(RawDepth[FieldIndex(id.xy)], kept), follow);
    if (all(id.xy % 4u == 0u)) {
        uint place = SmallIndex((uint2)tile);
        float before = PictureKeptOut[place];
        PictureKeptOut[place] = follow < 1.0f && DepthFieldNumber(before) ? lerp(before, small.x, follow) : small.x;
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
    uint2 cell = 4u * id.xy;
    if (all(cell < cells)) {
        uint index = FieldIndex(cell);
        InterlockedAdd(group_looked_at, 1u);
        if (DepthFieldNumber(RawDepth[index])) InterlockedAdd(group_numbers, 1u);
        if (any(Colour(index) > BLACK)) {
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
