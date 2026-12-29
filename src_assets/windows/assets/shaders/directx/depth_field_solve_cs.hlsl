// One solver for the three equations of the depth field: the shapes inside surfaces, the place
// sideways and the growth up and down. Unknown is one number x per cell:
//
//   sum over the four neighbours of  link * (x - neighbour)  +  tie * x  =  wish
//
// What is near settles on a grid itself in a few turns, one half of the chequerboard at a time.
// What is far settles on grids half as fine, and half of that again: a visit goes down to the
// coarsest grid, which gets most of the turns, and back up.
//
// A group works on 16 x 16 cells and reads as many more around them as its turns reach. So all the
// turns on a grid are one pass, with the same answer as turns that go over the whole picture.
// Its block of 32 x 32 holds eight turns on the way up and six on the way down.
//
//   coarsen_main   the links of the next coarser grid
//   down_main      turns, then what they leave over becomes the wish of the coarser grid
//   up_main        the coarser grid's answer added, then turns
//   pair_main      a whole visit to the two coarsest grids in one group
#include "include/depth_field.hlsl"

Texture2D<float4> Links : register(t0);                     // right, down, tie, 1 / sum of all five
Texture2D<float> Wish : register(t1);
Texture2D<float> Values : register(t2);                     // of this grid
Texture2D<float> Coarser : register(t3);
Texture2D<float4> CoarseLinks : register(t4);
SamplerState Linear : register(s0);

RWTexture2D<float> X : register(u0);
RWTexture2D<float> Rest : register(u1);
RWTexture2D<float4> LinksOut : register(u2);

static const uint FROM_VALUES = 1u;                         // bits of mode: what the turns start from,
static const uint FROM_COARSER = 2u;                        // added up. Without them it is nothing
static const uint LAST_TURNS = 20u;                         // on the coarsest grid
static const float NO_WAY = 1.0e6f;

// Between two grids, along each direction: the share of the nearer and of the other cell.
float Weight(uint i) {
    return i == 1u || i == 2u ? 1.0f - soft : soft;
}

float FromCoarser(int2 p) {
    return Coarser.SampleLevel(Linear, ((float2)(p >> 1) + 0.5f + soft * (float2)(2 * (p & 1) - 1)) / (float2)coarse, 0.0f);
}

// --- links ---------------------------------------------------------------------------------------

// From one coarse cell to the next: half of the inner link, the link between them, half of the other
// inner link. Where cells move as a whole, a weak inner link takes no more than half of it away.
float Way(float inner, float between, float other) {
    float share = 1.0f / (1.0f + 0.5f * between * (1.0f / max(inner, 1.0e-9f) + 1.0f / max(other, 1.0e-9f)));
    return between * (soft > 0.0f ? share : max(share, 0.5f));
}

// Four cells become one. At an odd edge the last one has no inner way.
float3 Together(int2 p) {
    int2 first = 2 * p, end = (int2)size;
    float3 sum = 0.0f;
    if (any(p < 0)) return sum;
    [unroll] for (int r = 0; r < 2; ++r) {
        int2 a = first + int2(0, r), b = first + int2(r, 0);
        sum.x += Way(Links[a].x, Links[a + int2(1, 0)].x, a.x + 3 < end.x ? Links[a + int2(2, 0)].x : NO_WAY);
        sum.y += Way(Links[b].y, Links[b + int2(0, 1)].y, b.y + 3 < end.y ? Links[b + int2(0, 2)].y : NO_WAY);
        sum.z += Links[a].z + Links[a + int2(1, 0)].z;
    }
    return sum;
}

[numthreads(8, 8, 1)]
void coarsen_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= coarse)) return;
    int2 p = (int2)id.xy;
    float3 here = Together(p);
    float sum = here.x + here.y + here.z + Together(p - int2(1, 0)).x + Together(p - int2(0, 1)).y;
    LinksOut[p] = float4(here, 1.0f / max(sum, 1.0e-12f));
}

// --- turns ---------------------------------------------------------------------------------------

#define BLOCK 32
groupshared float block_x[BLOCK * BLOCK];
groupshared float4 block_links[BLOCK * BLOCK];              // right, down, wish, 1 / sum

uint At(uint2 cell) {
    return cell.y * BLOCK + cell.x;
}

// The cells of the block that a thread reads, up to four.
uint2 Own(uint2 thread, uint part) {
    return thread + 16u * uint2(part & 1u, part >> 1u);
}

void Load(uint2 thread, int2 corner, uint side) {
    [unroll] for (uint part = 0u; part < 4u; ++part) {
        uint2 cell = Own(thread, part);
        if (all(cell < side)) {
            int2 p = corner + (int2)cell;
            float value = 0.0f;
            if (all(p >= 0) && all(p < (int2)size)) {
                if ((mode & FROM_VALUES) != 0u) value = Values[p];
                if ((mode & FROM_COARSER) != 0u) value += FromCoarser(p);
            }
            float4 links = Links[p];                        // outside the grid there are none
            block_x[At(cell)] = value;
            block_links[At(cell)] = float4(links.xy, Wish[p], links.w);
        }
    }
    GroupMemoryBarrierWithGroupSync();
}

float Around(uint i) {
    return block_links[i].x * block_x[i + 1u] + block_links[i].y * block_x[i + BLOCK] +
           block_links[i - 1u].x * block_x[i - 1u] + block_links[i - BLOCK].y * block_x[i - BLOCK];
}

// With every turn the cells whose neighbours are up to date are one row fewer on each side. All but
// the last two may step further than the equation says.
void Turn(uint2 thread, uint side, uint half) {
    [loop] for (uint turn = 0u; turn < turns; ++turn) {
        // Of the half that is due now every thread takes two cells.
        uint2 first = uint2(2u * (thread.x & 7u) + ((thread.y + turn + half) & 1u), thread.y + 16u * (thread.x >> 3u));
        [unroll] for (uint part = 0u; part < 2u; ++part) {
            uint2 cell = first + uint2(16u * part, 0u);
            if (all(cell > turn) && all(cell + turn + 1u < side)) {
                uint i = At(cell);
                float answer = (block_links[i].z + Around(i)) * block_links[i].w;
                block_x[i] = turn + 2u < turns ? lerp(block_x[i], answer, stride) : answer;
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

float LeftOver(uint i) {
    float4 k = block_links[i];
    return k.w > 0.0f ? k.z + Around(i) - block_x[i] / k.w : 0.0f;
}

[numthreads(16, 16, 1)]
void down_main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID) {
    uint reach = turns + 2u, side = 16u + 2u * reach;
    Load(local.xy, 16 * (int2)group.xy - (int)reach, side);
    Turn(local.xy, side, 0u);
    uint2 p = 16u * group.xy + local.xy, q = 8u * group.xy + local.xy;
    if (all(p < size)) X[p] = block_x[At(local.xy + reach)];
    if (any(local.xy >= 8u) || any(q >= coarse)) return;
    float sum = 0.0f;
    [unroll] for (uint j = 0u; j < 4u; ++j) {
        [unroll] for (uint i = 0u; i < 4u; ++i) {
            // After turns of both halves only the first one has anything left.
            if (turns == 0u || ((i + j) & 1u) == 0u) sum += Weight(i) * Weight(j) * LeftOver(At(2u * local.xy + reach - 1u + uint2(i, j)));
        }
    }
    Rest[q] = sum;
}

[numthreads(16, 16, 1)]
void up_main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID) {
    uint side = 16u + 2u * turns;
    Load(local.xy, 16 * (int2)group.xy - (int)turns, side);
    Turn(local.xy, side, 1u);
    uint2 p = 16u * group.xy + local.xy;
    if (all(p < size)) X[p] = block_x[At(local.xy + turns)];
}

// --- the two coarsest grids ----------------------------------------------------------------------

#define SMALL_CELLS 512
#define PAIR_CELLS 2048
#define EACH_CELL(i, c) [unroll] for (uint c = 0u, i = lane; c < PAIR_CELLS / SMALL_CELLS; ++c, i += SMALL_CELLS)
groupshared float small_x[SMALL_CELLS];
groupshared float pair_x[PAIR_CELLS];
groupshared float pair_left[PAIR_CELLS];

struct CellLinks {
    float right, down, left, up, inverse;
};

CellLinks LinksFrom(Texture2D<float4> links, int2 p) {
    float4 here = links[p];
    CellLinks k;
    k.right = here.x;
    k.down = here.y;
    k.left = links[p - int2(1, 0)].x;
    k.up = links[p - int2(0, 1)].y;
    k.inverse = here.w;
    return k;
}

float PairAround(uint i, CellLinks k) {
    uint2 p = uint2(i % size.x, i / size.x);
    float sum = 0.0f;
    if (p.x + 1u < size.x) sum += k.right * pair_x[i + 1u];
    if (p.y + 1u < size.y) sum += k.down * pair_x[i + size.x];
    if (p.x > 0u) sum += k.left * pair_x[i - 1u];
    if (p.y > 0u) sum += k.up * pair_x[i - size.x];
    return sum;
}

float SmallAround(uint i, CellLinks k) {
    uint2 p = uint2(i % coarse.x, i / coarse.x);
    float sum = 0.0f;
    if (p.x + 1u < coarse.x) sum += k.right * small_x[i + 1u];
    if (p.y + 1u < coarse.y) sum += k.down * small_x[i + coarse.x];
    if (p.x > 0u) sum += k.left * small_x[i - 1u];
    if (p.y > 0u) sum += k.up * small_x[i - coarse.x];
    return sum;
}

float FromSmall(int2 p) {
    int2 a = p >> 1, b = clamp(a + 2 * (p & 1) - 1, 0, (int2)coarse - 1);
    int width = (int)coarse.x;
    return lerp(lerp(small_x[a.y * width + a.x], small_x[a.y * width + b.x], soft),
                lerp(small_x[b.y * width + a.x], small_x[b.y * width + b.x], soft), soft);
}

// The finer one has at most four times SMALL_CELLS. Every thread keeps its own cells' links.
[numthreads(SMALL_CELLS, 1, 1)]
void pair_main(uint lane : SV_GroupIndex) {
    uint count = min(size.x * size.y, PAIR_CELLS);
    CellLinks links[PAIR_CELLS / SMALL_CELLS];
    float wish[PAIR_CELLS / SMALL_CELLS];
    bool inside[PAIR_CELLS / SMALL_CELLS], first[PAIR_CELLS / SMALL_CELLS];
    EACH_CELL(a, ca) {
        int2 p = int2(a % size.x, a / size.x);
        links[ca] = LinksFrom(Links, p);
        wish[ca] = Wish[p];
        inside[ca] = a < count;
        first[ca] = ((p.x + p.y) & 1) == 0;
        pair_x[a] = inside[ca] && (mode & FROM_VALUES) != 0u ? Values[p] : 0.0f;
        pair_left[a] = 0.0f;
    }
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint before = 0u; before < turns; ++before) {
        EACH_CELL(b, cb) if (inside[cb] && first[cb] == ((before & 1u) == 0u)) pair_x[b] = (wish[cb] + PairAround(b, links[cb])) * links[cb].inverse;
        GroupMemoryBarrierWithGroupSync();
    }
    EACH_CELL(c, cc) if (inside[cc] && first[cc]) pair_left[c] = wish[cc] + PairAround(c, links[cc]) - pair_x[c] / links[cc].inverse;
    GroupMemoryBarrierWithGroupSync();

    int2 here = int2(lane % coarse.x, lane / coarse.x);
    bool counts = lane < min(coarse.x * coarse.y, SMALL_CELLS);
    float left = 0.0f;
    [unroll] for (uint j = 0u; j < 4u; ++j) {
        [unroll] for (uint i = 0u; i < 4u; ++i) {
            int2 p = 2 * here - 1 + int2(i, j);
            if (((i + j) & 1u) == 0u && all(p >= 0) && all(p < (int2)size)) left += Weight(i) * Weight(j) * pair_left[p.y * (int)size.x + p.x];
        }
    }
    CellLinks k = LinksFrom(CoarseLinks, here);
    small_x[lane] = 0.0f;
    GroupMemoryBarrierWithGroupSync();
    // The longer this grid, the further beyond the equation a step has to go to reach its ends in time.
    float beyond = 2.0f / (1.0f + 2.2f / (float)max(coarse.x, coarse.y));
    [loop] for (uint last = 0u; last < LAST_TURNS; ++last) {
        if (counts && ((here.x + here.y + last) & 1u) == 0u) small_x[lane] += beyond * ((left + SmallAround(lane, k)) * k.inverse - small_x[lane]);
        GroupMemoryBarrierWithGroupSync();
    }

    // The other half is worked out anew at once.
    EACH_CELL(d, cd) if (inside[cd] && first[cd]) pair_x[d] += FromSmall(int2(d % size.x, d / size.x));
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint after = 0u; after < turns; ++after) {
        EACH_CELL(e, ce) if (inside[ce] && first[ce] == ((after & 1u) != 0u)) pair_x[e] = (wish[ce] + PairAround(e, links[ce])) * links[ce].inverse;
        GroupMemoryBarrierWithGroupSync();
    }
    EACH_CELL(f, cf) if (inside[cf]) X[uint2(f % size.x, f / size.x)] = pair_x[f];
}
