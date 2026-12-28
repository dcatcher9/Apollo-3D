// What the draw needs to lay the letters over the scene (include/host_sbs_letters.hlsl reads it):
// how much of a pixel is letter, what the picture is like behind letters, and which text each eye
// sees at an output place. All of it is done in tiles, and only where letters are now or were a
// moment ago, so a picture without text costs next to nothing.
#include "include/sbs_reprojection_v2_common.hlsl"
#include "include/host_sbs_shared_text_matte.hlsl"
#include "include/host_sbs_text_groups_common.hlsl"

RWTexture2D<uint> MapOut : register(u6);                  // LetterMap
RWTexture2D<unorm float> InkOut : register(u7);           // LetterInk
RWTexture2D<unorm float4> BehindOut : register(u7);       // LetterBehind for a picture of display codes
RWTexture2D<float4> BehindLinearOut : register(u7);       // and for one of linear light

// ---- Which tiles have work? ----

// Work is the first list of sizes here; its triples 2, 3 and 4 are for tiles of the picture, of the
// memory and of the letter map.
void TakeTile(uint tile, uint at, uint2 grid, uint triple) {
    uint count = grid.x * grid.y;
    if (tile >= count || Store[at + tile] == 0u) return;
    Store[at + tile] = 0u;
    uint slot;
    Work.InterlockedAdd(12u * triple, 1u, slot);
    Store[at + count + slot] = tile;
}

[numthreads(64, 1, 1)]
void list_main(uint3 tid : SV_DispatchThreadID) {
    TakeTile(tid.x, TilesAt, TileGrid(), 2u);
    TakeTile(tid.x, MemoryTilesAt, MemoryGrid(), 3u);
    TakeTile(tid.x, MapTilesAt, MapGrid(), 4u);
}

[numthreads(32, 32, 1)]
void wipe_main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID) {
    uint2 grid = MapGrid();
    uint tile = Store[MapTilesAt + grid.x * grid.y + group.x];
    MapOut[TILE * uint2(tile % grid.x, tile / grid.x) + local.xy] = 0u;
}

uint2 TileCorner(uint tile) { return TILE * uint2(tile % TileGrid().x, tile / TileGrid().x); }

// ---- The letters' soft edge, the holes they leave, and where each eye sees them ----

#define REACH 15u                           // HoleReach() at V2_TEXT_BAND_MAX_EXTENT rows
#define TALL (TILE + 2u * REACH)
#define NONE 1000

groupshared uint inked[TALL * 3u];          // letters in and around the tile, 96 pixels per row
groupshared int beside[TALL * TILE];        // the nearest letter in the same row, to the right positive
groupshared uint holes[TILE], hasHoles;

// 32 pixels of a row of `inked` from a place on.
uint Inked(uint row, uint from) {
    uint at = 3u * row + (from >> 5u), by = from & 31u;
    return by ? (inked[at] >> by) | (inked[at + 1u] << (32u - by)) : inked[at];
}

// Nearer texts have larger values, so that of two texts at one place the nearer is seen.
uint Nearness(float4 way) {
    float depth = 0.5f * (way.x - way.z) / float(Picture.x);
    return uint(1.5f + 65534.0f * saturate(0.5f + 0.5f * depth / V2_SHIFT_LIMIT));
}

[numthreads(32, 32, 1)]
void edge_main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint lane : SV_GroupIndex) {
    uint tile = Store[TilesAt + TileGrid().x * TileGrid().y + group.x];
    uint2 corner = TileCorner(tile);
    uint reach = HoleReach(), tall = TILE + 2u * reach;
    if (lane < 3u * tall) {
        int y = int(corner.y + lane / 3u) - int(reach), column = int(corner.x / 32u + lane % 3u) - 1;
        bool inside = y >= 0 && y < int(Picture.y) && column >= 0 && column < int(Columns());
        inked[lane] = inside ? Store[LettersAt(uint(column), uint(y))] : 0u;
    }
    if (lane < TILE) holes[lane] = 0u;
    if (lane == 0u) hasHoles = 0u;
    GroupMemoryBarrierWithGroupSync();

    [loop] for (uint i = lane; i < TILE * tall; i += TILE * TILE) {
        uint row = i / TILE, x = TILE + i % TILE;
        uint right = Inked(row, x) & ((2u << reach) - 1u);
        uint left = Inked(row, x - reach) & ((1u << reach) - 1u);
        int nearest = right ? int(firstbitlow(right)) : NONE;
        int back = left ? int(reach - firstbithigh(left)) : NONE;
        beside[i] = back < nearest ? -back : nearest;
    }
    GroupMemoryBarrierWithGroupSync();

    uint2 pixel = corner + local.xy;
    int2 letter = 0;
    int distance_squared = NONE * NONE;
    [loop] for (uint k = 0u; k <= 2u * reach; ++k) {
        int2 to = int2(beside[(local.y + k) * TILE + local.x], int(k) - int(reach));
        if (dot(to, to) < distance_squared) {
            distance_squared = dot(to, to);
            letter = to;
        }
    }
    uint number = 0u;
    if (distance_squared <= int(reach * reach) && all(pixel < Picture)) number = TextNumber(uint2(int2(pixel) + letter));
    // Full up to half a pixel inside the edge's width, gone a pixel and a half outside of it.
    float opacity = number ? saturate(0.5f * (float(Point()) + 1.5f - sqrt(float(distance_squared)))) : 0.0f;
    InkOut[pixel] = opacity;
    if (number) {
        InterlockedOr(holes[local.y], 1u << local.x);
        InterlockedOr(hasHoles, 1u);
    }
    if (opacity > 0.0f) {
        float4 way = LetterShift[number - 1u];
        uint value = Nearness(way) << 16u | number;
        int2 eye_size = int2(MapEye());
        [unroll] for (uint eye = 0u; eye < 2u; ++eye) {
            // The linear sample of this pixel reaches one pixel to every side of its centre.
            int2 first = int2(floor((float2(pixel) - 0.5f + (eye ? way.zw : way.xy)) / LETTER_MAP_STEP));
            [unroll] for (uint j = 0u; j < 4u; ++j) {
                int2 texel = first + int2(j & 1u, j >> 1u);
                uint old;
                if (all(texel >= 0) && all(texel < eye_size))
                    InterlockedMax(MapOut[uint2(texel) + uint2(0u, eye * uint(eye_size.y))], value, old);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (lane < TILE && corner.y + lane < Picture.y) Store[HolesAt + LettersAt(corner.x / 32u, corner.y + lane)] = holes[lane];
    if (lane == 0u) Store[TilesAt + tile] = hasHoles ? TILE_WRITTEN : 0u;
}

// ---- What the picture is like behind the letters ----

// From a pixel in a hole eight ways lead out of it. The first pixel outside every hole counts on
// each way, nearer ones more. The holes around a tile are laid out as lines of bits, one line per
// way through the tile, so that a way's end is one search for a clear bit.

#define FILL_STEPS 40u    // of Fine() pixels: further away nothing counts
#define SIDE_WORDS 7u     // the most words of 32 pixels beside the tile, at V2_TEXT_BAND_MAX_EXTENT rows
#define DOWN 0u           // 32 lines straight down, one per column
#define FALLING 32u       // 63 lines down to the right
#define RISING 96u        // 63 lines down to the left
#define ACROSS 160u       // 32 lines to the right, one per row
#define BUNDLES 6u        // of 32 lines; all but the last one run from row to row

groupshared uint lines[32u * (2u * SIDE_WORDS + 1u) * BUNDLES];

uint LineAt(uint line_index, uint word) { return (32u * word + (line_index & 31u)) * BUNDLES + (line_index >> 5u); }
uint FillReach() { return FILL_STEPS * Fine(); }
uint SideWords() { return (FillReach() + 31u) / 32u; }

// 32 pixels of holes from a place on. Beside the picture nothing can be taken either.
uint HoleWord(int column, int y) {
    if (column < 0 || column >= int(Columns()) || y < 0 || y >= int(Picture.y)) return 0xffffffffu;
    uint beyond = 32u * uint(column) + 32u > Picture.x ? 0xffffffffu << (Picture.x & 31u) : 0u;
    return Store[HolesAt + LettersAt(uint(column), uint(y))] | beyond;
}
uint Holes(int x, int y) {
    uint by = uint(x) & 31u;
    uint word = HoleWord(x >> 5, y);
    return by ? word >> by | HoleWord((x >> 5) + 1, y) << (32u - by) : word;
}

// How far it is from a place on a line to the first pixel outside every hole, up and down the
// line. 0 if there is none within reach.
uint2 WaysOut(uint line_index, uint at) {
    uint words = 2u * SideWords() + 1u, reach = FillReach();
    uint2 found = 0u;
    int word = int(at >> 5u);
    uint open = ~lines[LineAt(line_index, word)] & ~(0xffffffffu >> (31u - (at & 31u)));
    [loop] while (!open && word + 1 < int(words)) open = ~lines[LineAt(line_index, ++word)];
    if (open) found.x = 32u * word + firstbitlow(open) - at;
    word = int(at >> 5u);
    open = ~lines[LineAt(line_index, word)] & ((1u << (at & 31u)) - 1u);
    [loop] while (!open && word > 0) open = ~lines[LineAt(line_index, --word)];
    if (open) found.y = at - (32u * word + firstbithigh(open));
    return found <= reach ? found : 0u;
}

void Gather(inout float4 sum, uint2 pixel, int2 way, uint steps) {
    if (!steps) return;
    float3 colour = SourceColor.Load(int3(int2(subtitle_render_source.xy + pixel) + int(steps) * way, 0)).rgb;
    if (all(isfinite(colour))) sum += float4(colour, 1.0f) / float(steps * steps * uint(dot(way, way)));
}

float4 Behind(uint3 group, uint3 local, uint lane, out uint2 pixel) {
    uint2 corner = TileCorner(Store[TilesAt + TileGrid().x * TileGrid().y + group.x]);
    pixel = corner + local.xy;
    uint side = SideWords(), words = 2u * side + 1u;
    // Every row around the tile gives one pixel to each line that runs down through the tile.
    [loop] for (uint i = lane; i < 32u * words * BUNDLES; i += TILE * TILE) {
        uint row = i / BUNDLES, bundle = i % BUNDLES;
        int off = int(row) - int(32u * side), y = int(corner.y) + off;
        uint word;
        if (bundle == 0u) word = HoleWord(int(corner.x / 32u), y);
        else if (bundle < 3u) word = Holes(int(corner.x) - 31 + off + int(32u * (bundle - 1u)), y);
        else if (bundle < 5u) word = Holes(int(corner.x) - off + int(32u * (bundle - 3u)), y);
        else word = HoleWord(int(corner.x / 32u + row / 32u) - int(side), int(corner.y + row % 32u));
        lines[i] = word;
    }
    GroupMemoryBarrierWithGroupSync();
    // Squares of 32 rows and 32 lines are turned over in place, halves first, then their halves.
    [unroll] for (uint by = 16u; by; by >>= 1u) {
        [loop] for (uint k = lane; k < 16u * words * (BUNDLES - 1u); k += TILE * TILE) {
            uint pair = k / (BUNDLES - 1u);
            uint one = (2u * pair - (pair & (by - 1u))) * BUNDLES + k % (BUNDLES - 1u), other = one + by * BUNDLES;
            uint swap = (lines[one] >> by ^ lines[other]) & (0xffffffffu / ((1u << by) + 1u));
            lines[one] ^= swap << by;
            lines[other] ^= swap;
        }
        GroupMemoryBarrierWithGroupSync();
    }
    bool hole = all(pixel < Picture) && (lines[LineAt(ACROSS + local.y, side)] >> local.x & 1u);
    if (!hole) return 0.0f;
    uint2 down = WaysOut(DOWN + local.x, 32u * side + local.y);
    uint2 falling = WaysOut(FALLING + local.x + 31u - local.y, 32u * side + local.y);
    uint2 rising = WaysOut(RISING + local.x + local.y, 32u * side + local.y);
    uint2 right = WaysOut(ACROSS + local.y, 32u * side + local.x);
    float4 sum = 0.0f;
    Gather(sum, pixel, int2(0, 1), down.x);
    Gather(sum, pixel, int2(0, -1), down.y);
    Gather(sum, pixel, int2(1, 1), falling.x);
    Gather(sum, pixel, int2(-1, -1), falling.y);
    Gather(sum, pixel, int2(-1, 1), rising.x);
    Gather(sum, pixel, int2(1, -1), rising.y);
    Gather(sum, pixel, int2(1, 0), right.x);
    Gather(sum, pixel, int2(-1, 0), right.y);
    // Deep inside a large hole nothing is found: the picture stays as it is.
    if (sum.a == 0.0f) return float4(SourceColor.Load(int3(subtitle_render_source.xy + pixel, 0)).rgb, 1.0f);
    return float4(sum.rgb / sum.a, 1.0f);
}

[numthreads(32, 32, 1)]
void fill_main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint lane : SV_GroupIndex) {
    uint2 pixel;
    float4 behind = Behind(group, local, lane, pixel);
    BehindOut[pixel] = behind;
}

[numthreads(32, 32, 1)]
void fill_linear_main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint lane : SV_GroupIndex) {
    uint2 pixel;
    float4 behind = Behind(group, local, lane, pixel);
    BehindLinearOut[pixel] = behind;
}
