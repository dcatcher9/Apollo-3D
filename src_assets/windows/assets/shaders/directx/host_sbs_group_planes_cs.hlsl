// What lies under each text: the 95 % and the 5 % point of the scene's shift under its letters, the
// scene's own move there, and the text's place in the picture.
#include "include/sbs_reprojection_v2_common.hlsl"
#include "include/host_sbs_shared_text_matte.hlsl"
#include "include/host_sbs_text_groups_common.hlsl"

// Finite signed floats as unsigned keys of the same order.
uint OrderedKey(float value) {
    uint bits = asuint(value);
    return bits ^ ((bits >> 31u) ? 0xffffffffu : 0x80000000u);
}

// Interpolated in full precision, so that the ranks do not depend on the few fraction bits of the
// sampler.
float ShiftUnder(uint2 pixel) {
    uint2 size;
    BaseParallax.GetDimensions(size.x, size.y);
    float2 cell = float2(Origin) + (float2(pixel) + 0.5f) * (float2(Extent) / float2(Picture));
    float2 at = clamp(cell - 0.5f, 0.0f, float2(size - 1u));
    uint2 a = uint2(at), b = min(a + 1u, size - 1u);
    float2 f = frac(at);
    return lerp(lerp(BaseParallax[a], BaseParallax[uint2(b.x, a.y)], f.x),
                lerp(BaseParallax[uint2(a.x, b.y)], BaseParallax[b], f.x), f.y);
}

// How far the scene has moved both eyes' pictures alike at a place of the picture: near things are
// taller and wider, and the background is pulled in beside them. Shares of the width and height.
float2 SceneMove(float2 place) {
    float2 cells = float2(Extent), field, grid;
    ShownRows.GetDimensions(grid.x, grid.y);
    EyeShifts.GetDimensions(field.x, field.y);
    // Which output row shows the source row `place.y`?
    float row = place.y;
    [unroll] for (uint i = 0u; i < 2u; ++i)
        row = place.y - ShownRows.SampleLevel(LinearSampler, float2(place.x, row) * cells / (4.0f * grid), 0.0f);
    float2 cell = float2(Origin) + clamp(float2(place.x, row) * cells, 0.5f, cells - 0.5f);
    float left = EyeShifts.SampleLevel(LinearSampler, cell / field, 0.0f);
    float right = EyeShifts.SampleLevel(LinearSampler, cell / field + float2(0.0f, 0.5f), 0.0f);
    return float2(0.5f * (left - right), row - place.y);
}

// Marks the tiles that a box of pixels touches, `size` pixels each.
void MarkTiles(uint at, uint2 low, uint2 high, uint size, uint columns) {
    [loop] for (uint y = low.y / size; y <= high.y / size; ++y) {
        [loop] for (uint x = low.x / size; x <= high.x / size; ++x) {
            uint tile = at + y * columns + x, old;
            if (!(Store[tile] & TILE_LETTERS)) InterlockedOr(Store[tile], TILE_LETTERS, old);
        }
    }
}

[numthreads(16, 16, 1)]
void collect_main(uint3 tid : SV_DispatchThreadID) {
    uint2 block = tid.xy;
    if (any(block >= Blocks)) return;
    uint label = Groups[block];
    if (!label) return;
    uint text = TextAt(Store[RootAt(label) + BLOCK_TEXT]);
    uint key = KeysAt + Store[text + TEXT_START] + Store[BlockAt(block) + BLOCK_OFFSET];
    uint2 first = FirstPixel(4u * block), end = FirstPixel(4u * block + 4u);
    uint2 low = 0xffffffffu, high = 0u;
    bool unusable = false;
    [loop] for (uint y = first.y; y < end.y; ++y) {
        [loop] for (uint column = first.x >> 5u; 32u * column < end.x; ++column) {
            uint letters = Store[LettersAt(column, y)] & Span(first.x, end.x, column);
            if (!letters) continue;
            low = min(low, uint2(32u * column + firstbitlow(letters), y));
            high = max(high, uint2(32u * column + firstbithigh(letters), y));
            [loop] while (letters) {
                float shift = ShiftUnder(uint2(32u * column + firstbitlow(letters), y));
                letters &= letters - 1u;
                bool sound = isfinite(shift) && abs(shift) <= V2_SHIFT_LIMIT;
                unusable = unusable || !sound;
                Store[key++] = OrderedKey(shift);
            }
        }
    }
    uint cells = countbits(Coverage[block]);
    float2 centre = (float2(4u * block + 2u) - float2(Origin)) / float2(Extent);
    float2 move = SceneMove(centre) * (float(cells) / float(Store[text + TEXT_CELLS]));
    unusable = unusable || any(!isfinite(move));
    uint old;
    if (unusable) InterlockedOr(Store[text + TEXT_UNUSABLE], 1u, old);
    else {
        InterlockedAdd(Store[text + TEXT_MOVE], asuint(int(round(move.x * MOVE_UNIT))), old);
        InterlockedAdd(Store[text + TEXT_MOVE + 1u], asuint(int(round(move.y * MOVE_UNIT))), old);
    }
    // Most blocks lie inside of what is already known; only the others have to queue.
    if (low.x < Store[text + TEXT_BOX]) InterlockedMin(Store[text + TEXT_BOX], low.x, old);
    if (low.y < Store[text + TEXT_BOX + 1u]) InterlockedMin(Store[text + TEXT_BOX + 1u], low.y, old);
    if (high.x > Store[text + TEXT_BOX + 2u]) InterlockedMax(Store[text + TEXT_BOX + 2u], high.x, old);
    if (high.y > Store[text + TEXT_BOX + 3u]) InterlockedMax(Store[text + TEXT_BOX + 3u], high.y, old);
    uint reach = HoleReach();
    MarkTiles(TilesAt, max(low, reach) - reach, min(high + reach, Picture - 1u), TILE, TileGrid().x);
    MarkTiles(MemoryTilesAt, low, high, Point() * MEMORY_TILE, MemoryGrid().x);
}

// Select both exact signed FP32 ranks from most to least significant byte. The two dispatch sizes
// are the number of texts and the number of chunks: even one large subtitle uses many groups.
// Eight copies with an odd stride spread updates to popular bins across banks.
groupshared uint histogram[8 * 513];
groupshared uint partial[32], prefix[2], nextRank[2];

[numthreads(512, 1, 1)]
void histogram_main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint chunk = ChunkAt(group.x), text = TextAt(Store[chunk]);
    uint first = Store[text + TEXT_START] + (group.x - Store[text + TEXT_CHUNK]) * CHUNK_KEYS;
    uint end = min(first + CHUNK_KEYS, Store[text + TEXT_END]);
    uint shift = Store[text + TEXT_DIGIT], mask = ~(0xffffffffu >> (24u - shift));
    uint a = Store[text + TEXT_KEYS], b = Store[text + TEXT_KEYS + 1u];
    [unroll] for (uint h = 0u; h < 8u; ++h) histogram[513u * h + lane] = 0u;
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint i = first + lane; i < end; i += 512u) {
        uint key = Store[KeysAt + i];
        uint bin = ((key >> shift) & 255u) + (lane & 7u) * 513u;
        if ((key & mask) == a) InterlockedAdd(histogram[bin], 1u);
        if (a != b && (key & mask) == b) InterlockedAdd(histogram[256u + bin], 1u);
    }
    GroupMemoryBarrierWithGroupSync();
    uint sum = 0u;
    [unroll] for (uint k = 0u; k < 8u; ++k) sum += histogram[k * 513u + lane];
    Store[chunk + 1u + lane] = sum;
}

[numthreads(512, 1, 1)]
void quantiles_main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint text = TextAt(group.x);
    uint shift = Store[text + TEXT_DIGIT];
    uint a = Store[text + TEXT_KEYS], b = Store[text + TEXT_KEYS + 1u];
    uint which = lane >> 8u;
    uint rank = Store[text + TEXT_RANKS + which];
    uint first = Store[text + TEXT_CHUNK];
    uint chunks = (Store[text + TEXT_END] - Store[text + TEXT_START] + CHUNK_KEYS - 1u) / CHUNK_KEYS;
    uint bin = a == b ? lane & 255u : lane;
    uint sum = 0u;
    [loop] for (uint i = 0u; i < chunks; ++i) sum += Store[ChunkAt(first + i) + 1u + bin];
    uint own = sum;
    histogram[lane] = sum;
    GroupMemoryBarrierWithGroupSync();
    uint bucket = lane & 255u;
    // Sum 16-bin chunks in parallel. Each lane then reads the
    // preceding chunk totals and its own partial chunk, without a
    // barrier at every bit of the scan.
    uint base = lane & ~15u;
    [unroll] for (uint j = 0u; j < 15u; ++j) {
        if (j < (lane & 15u)) sum += histogram[base + j];
    }
    if ((lane & 15u) == 15u) partial[lane >> 4u] = sum;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint t = 0u; t < 15u; ++t) {
        if (t < (bucket >> 4u)) sum += partial[(lane >> 8u) * 16u + t];
    }
    uint prior = sum - own;
    if (prior <= rank && rank < sum) {
        prefix[which] = (which ? b : a) | (bucket << shift);
        nextRank[which] = rank - prior;
    }
    AllMemoryBarrierWithGroupSync();
    if (lane == 0u) Store[text + TEXT_DIGIT] = shift - 8u;
    if (lane < 2u) {
        Store[text + TEXT_KEYS + lane] = prefix[lane];
        Store[text + TEXT_RANKS + lane] = nextRank[lane];
    }
}

// Texts are numbered by their place, from the top down and from left to right, so that nothing the
// viewer sees depends on the order in which the card happened to find them.
bool StandsBefore(uint a, uint b) {
    uint3 one = uint3(Store[a + TEXT_BOX + 1u], Store[a + TEXT_BOX], Store[a + TEXT_LABEL]);
    uint3 other = uint3(Store[b + TEXT_BOX + 1u], Store[b + TEXT_BOX], Store[b + TEXT_LABEL]);
    return one.x < other.x || (one.x == other.x && (one.y < other.y || (one.y == other.y && one.z < other.z)));
}

groupshared uint textsBefore;
[numthreads(64, 1, 1)]
void order_main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint text = TextAt(group.x);
    if (lane == 0u) textsBefore = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint count = 0u;
    [loop] for (uint other = lane; other < Table[STEP_FOUND]; other += 64u)
        count += uint(!Store[TextAt(other) + TEXT_UNUSABLE] && StandsBefore(TextAt(other), text));
    InterlockedAdd(textsBefore, count);
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0u) {
        bool usable = !Store[text + TEXT_UNUSABLE];
        Store[RootAt(Store[text + TEXT_LABEL]) + BLOCK_TEXT] = usable ? textsBefore + 1u : 0u;
        uint old;
        if (usable) {
            Store[OrderAt + textsBefore] = group.x;
            InterlockedAdd(Table[STEP_TEXTS], 1u, old);
        }
    }
}
