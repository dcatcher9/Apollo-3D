// The network's depth without its tremble, and the range it is shown in.
//
// Only this filter uses earlier observations of a surface. A cut starts with
// the new observation, and all placement and warp passes use this frame alone.
//
//   picture_main    current depth and change in grey and depth per 4 x 4 tile
//   structure_main  picture agreement per 32 x 32 block
//   change_main     local response and common depth drift every eight cells
//   calm_main       update depth and tile evidence once per observation
//   tails_main      counts every fourth cell of the calmed depth; black points say nothing about a scene
//   state_main      far end, scale and page from the farthest and nearest twentieth, over one second
#include "include/depth_field.hlsl"

StructuredBuffer<float> RawDepth : register(t0);            // the network's answer, nearer = larger, field positions
StructuredBuffer<float> ModelInput : register(t1);
StructuredBuffer<DepthFieldState> State : register(t2);
Texture2D<float> DepthIn : register(t3);                    // kept depth
Texture2D<float4> Change : register(t4);                    // local response, surface depth, transient drift, unused
Texture2D<float4> Picture : register(t5);                   // grey, more than the kept one; change of the depth: mean, largest
Texture2D<float4> Structure : register(t6);                 // structure now, kept, shared, change of light
StructuredBuffer<float2> PictureKept : register(t7);        // kept grey, previous signed residual
SamplerState Linear : register(s0);

RWTexture2D<float> Output : register(u0);                   // kept depth
RWStructuredBuffer<uint> Tails : register(u1);              // counts, sums inside the boxes, looked at, numbers
RWStructuredBuffer<DepthFieldState> StateOut : register(u2);
RWTexture2D<float4> Tiles : register(u3);
RWTexture2D<float4> Response : register(u3);                // change_main only
RWStructuredBuffer<float2> PictureKeptOut : register(u4);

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
static const float COHERENT_CHANGE = 0.025f;               // of the depth scale when evidence agrees across the neighbourhood
static const float LIGHT_CHANGE = 0.05f;                    // difference / sum, beyond this strong light changes count less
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

// Invalid samples can borrow depth only from the same scene.
float Clean(float raw, float kept) {
    return DepthFieldNumber(raw) ? clamp(raw, 0.0f, DEPTH_LIMIT) : kept;
}

[numthreads(8, 8, 1)]
void picture_main(uint3 id : SV_DispatchThreadID) {
    uint2 begin = 4u * id.xy;
    if (any(begin >= cells)) return;
    uint2 end = min(begin + 4u, cells), part = end - begin;
    bool fresh = State[0].fresh != 0u;
    float grey = 0.0f, change = 0.0f, most = 0.0f;
    [loop] for (uint y = begin.y; y < end.y; ++y) {
        [loop] for (uint x = begin.x; x < end.x; ++x) {
            uint index = FieldIndex(uint2(x, y));
            grey += dot(Colour(index), GREY);
            float kept = fresh ? 0.0f : DepthIn[uint2(x, y)];
            float current = Clean(RawDepth[index], kept);
            float more = current - kept;
            change += more;
            most = max(most, abs(more));
        }
    }
    float count = (float)(part.x * part.y);
    grey /= count;
    float before = fresh ? grey : PictureKept[SmallIndex(id.xy)].x;
    Tiles[id.xy] = float4(grey, grey - before, change / count, most);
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
    if (State[0].fresh != 0u) {
        Tiles[id.xy] = 0.0f;
        return;
    }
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
    // A smooth moving surface may change grey but keep the same texture.
    // Weigh each block before averaging: ignore grain and discount a large
    // change of light, which by itself says little about a change of depth.
    float difference = abs(mean.x - mean.y);
    float photo = DepthFieldStep(PICTURE_CHANGE, 2.0f * PICTURE_CHANGE, difference);
    float relative = difference / max(LIGHT_CHANGE * (mean.x + mean.y), 1.0f);
    photo *= 1.0f - DepthFieldStep(1.0f, 2.0f, relative);
    float normalizer = 1.0f + most / STRONG;
    float signal = DepthFieldStep(0.0f, GRAIN, max(0.0f, 2.0f * (most - products.z) / normalizer));
    Tiles[id.xy] = float4(products / normalizer, saturate(photo + signal));
}

static const float KERNEL5[5] = {1.0f / 16.0f, 4.0f / 16.0f, 6.0f / 16.0f, 4.0f / 16.0f, 1.0f / 16.0f};

float SameSurface(float distance, float scale) {
    return 1.0f - DepthFieldStep(0.25f * FULL_CHANGE * scale, 0.5f * FULL_CHANGE * scale, distance);
}

// A texture can move while the model shifts an entire surface in depth.
// Estimate only the part shared by nearby tiles on the same surface. A
// large within-tile jump marks an unreliable match across observations.
float2 SurfaceDrift(int2 centre, float scale) {
    float reference = DepthIn[min(4u * (uint2)centre, cells - 1u)];
    float4 moments = 0.0f;
    float surface = 0.0f;
    [loop] for (int y = -2; y <= 2; ++y) {
        [unroll] for (int x = -2; x <= 2; ++x) {
            int2 tile = clamp(centre + int2(x, y) * 4, 0, (int2)SmallPicture() - 1);
            float2 change = Picture[tile].zw;
            float kept = DepthIn[min(4u * (uint2)tile + 2u, cells - 1u)];
            float previous = PictureKept[SmallIndex((uint2)tile)].y;
            float w = SameSurface(max(abs(reference - kept), change.y), scale);
            moments += w * float4(change.x, change.x * change.x, previous, 1.0f);
            surface += w * (kept + change.x);
        }
    }
    float inv = 1.0f / max(1.0f, moments.w);
    float mean = moments.x * inv, power = mean * mean;
    float variance = max(moments.y * inv - power, 0.0f);
    float continuing = max(0.0f, moments.z * inv * mean);
    // A spread of one eighth of the mean or a preceding step of the
    // same sign at a quarter of its size rules out a uniform transient.
    float unit = COHERENT_CHANGE * scale;
    float floorPower = max(unit * unit, 64.0f * variance + 4.0f * continuing);
    float support = DepthFieldStep(4.0f, 8.0f, moments.w);
    float transient = support * DepthFieldStep(1.0f, 2.0f, power / floorPower);
    return float2(surface * inv, mean * transient);
}

[numthreads(8, 8, 1)]
void change_main(uint3 id : SV_DispatchThreadID) {
    if (any(8u * id.xy >= cells)) return;
    if (State[0].fresh != 0u) {
        Response[id.xy] = 0.0f;
        return;
    }
    // A bilinear fetch averages four tiles. The nine fetches cover 24 x 24 cells.
    float2 evidence = 0.0f;
    [unroll] for (int v = -1; v <= 1; ++v) {
        [unroll] for (int u = -1; u <= 1; ++u) {
            float2 uv = (2.0f * ((float2)id.xy + float2(u, v)) + 1.0f) / (float2)SmallPicture();
            evidence += Picture.SampleLevel(Linear, uv, 0.0f).zw;
        }
    }
    float2 blocks = (float2)((cells + 31u) / 32u), place = ((float2)id.xy + 0.5f) / 4.0f;
    float4 around = 0.0f;
    [unroll] for (int j = -2; j <= 2; ++j) {
        [unroll] for (int i = -2; i <= 2; ++i) {
            float w = KERNEL5[i + 2] * KERNEL5[j + 2];
            float2 uv = (place + float2(i, j)) / blocks;
            around += w * Structure.SampleLevel(Linear, uv, 0.0f);
        }
    }
    float3 structure = Structure.SampleLevel(Linear, place / blocks, 0.0f).xyz + SURROUNDINGS * around.xyz + FAINT;
    float alike = structure.z / sqrt(structure.x * structure.y);

    float scale = State[0].scale;
    float coherent = saturate(abs(evidence.x) / max(evidence.y, 1.0e-5f));
    float depth = abs(evidence.x / 9.0f) / (FULL_CHANGE * scale);
    float structural = max(1.0f - alike, 0.0f) / OTHER_PICTURE;
    // Coherent changes use the shorter depth scale. Limit their contribution
    // before interpolation so an isolated large step cannot pull its neighbours.
    float gain = FULL_CHANGE / COHERENT_CHANGE - 1.0f;
    float agreement = DepthFieldStep(0.5f, 1.0f, coherent);
    float response = depth + structural + coherent * (agreement * saturate(gain * depth) + gain * around.w);
    Response[id.xy] = float4(response, SurfaceDrift(2 * (int2)id.xy + 1, scale), 0.0f);
}

// Interpolate at each cell to avoid tile steps. Use the current depth
// as the guide so newly visible cells join their own surface immediately.
float DriftAt(uint2 cell, float current, float scale) {
    float2 local = ((float2)cell + 0.5f) / 8.0f - 0.5f;
    int2 anchor = (int2)round(local);
    float2 sum = 0.0f;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            int2 at = anchor + int2(x, y);
            float2 guide = Change[clamp(at, 0, (int2)((cells + 7u) / 8u) - 1)].yz;
            float2 tent = max(0.0f, 1.5f - abs((float2)at - local));
            float w = SameSurface(abs(guide.x - current), scale) * (tent.x * tent.y);
            sum += w * float2(guide.y, 1.0f);
        }
    }
    return sum.x / max(0.05f, sum.y);
}

[numthreads(8, 8, 1)]
void calm_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= cells)) return;
    int2 tile = (int2)(id.xy / 4u);
    float4 small = Picture[tile];
    float raw = RawDepth[FieldIndex(id.xy)];
    uint place = SmallIndex((uint2)tile);
    bool first = all(id.xy % 4u == 0u);
    if (State[0].fresh != 0u) {
        Output[id.xy] = Clean(raw, 0.0f);
        if (first) PictureKeptOut[place] = float2(small.x, 0.0f);
        return;
    }

    float kept = Output[id.xy], current = Clean(raw, kept);
    float scale = State[0].scale;
    float2 uv = (4.0f * (float2)tile + 2.0f) / (8.0f * (float2)((cells + 7u) / 8u));
    float response = Change.SampleLevel(Linear, uv, 0.0f).x;
    float picture = 0.0f;
    [unroll] for (uint i = 0u; i < 5u; ++i) picture = max(picture, abs(Picture[clamp(tile + CROSS[i], 0, (int2)SmallPicture() - 1)].y));
    float here = saturate(picture / PICTURE_CHANGE - 1.0f) * DepthFieldStep(0.0f, FULL_CHANGE * scale, small.w);
    float slow = 1.0f - exp(-State[0].elapsed / 0.4f);
    // A quintic ramp has zero first and second derivatives at both
    // ends. Kinks here would be amplified by the later shape solve.
    float x = saturate(response);
    float eased = saturate(x * x * x * (10.0f + x * (6.0f * x - 15.0f)));
    float follow = lerp(slow, 1.0f, max(eased, here));

    // Only slow the common component of the fast update. On an existing
    // surface never cancel more than the local step in the same direction.
    // Across an occlusion the old depth belongs to a different surface.
    float drift = DriftAt(id.xy, current, scale);
    float delta = current - kept;
    float agreed = saturate(delta * drift / max(drift * drift, 1.0e-5f));
    float newSurface = DepthFieldStep(0.25f * FULL_CHANGE * scale, FULL_CHANGE * scale, abs(delta));
    float correction = (follow - slow) * drift * max(agreed, newSurface);
    Output[id.xy] = clamp(lerp(kept, current, follow) - correction, 0.0f, DEPTH_LIMIT);
    if (first) {
        float before = PictureKeptOut[place].x;
        float grey = follow < 1.0f && DepthFieldNumber(before) ? lerp(before, small.x, follow) : small.x;
        float reliable = 1.0f - DepthFieldStep(0.5f * FULL_CHANGE * scale, FULL_CHANGE * scale, small.w);
        PictureKeptOut[place] = float2(grey, reliable * small.z);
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
            float place = DepthIn[cell] * BOXES_PER_UNIT;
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
    } else if (state.fresh != 0u || !begun || state.authorised != V2_CONTRACT_TAG) {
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
