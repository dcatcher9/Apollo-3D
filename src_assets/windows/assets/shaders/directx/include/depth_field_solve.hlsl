// Solves  sum of links x (x - neighbour) + tie x = b  over the whole picture from nothing: the
// coarsest grid first, then finer and finer, each with one or more rounds down to the coarsest
// grid and back. Half of the chequerboard at a time, in place.
//
// With DEPTH_FIELD_PLAIN_LINKS all links of a grid are alike (`across`, `down`) and only the tie
// is a picture; otherwise the links are pictures too: right, down, tie, 1 / sum.
#include "include/depth_field.hlsl"

#ifdef DEPTH_FIELD_PLAIN_LINKS
#define LINKS_TEXTURE Texture2D<float>
#else
#define LINKS_TEXTURE Texture2D<float4>
#endif
LINKS_TEXTURE Links : register(t0);                         // plain links: only the tie
Texture2D<float> Wish : register(t1);
Texture2D<float> Coarser : register(t2);
Texture2D<float> Left : register(t3);                       // half width: what the first half leaves
LINKS_TEXTURE CoarseLinks : register(t4);
SamplerState Linear : register(s0);

RWTexture2D<float> X : register(u0);
RWTexture2D<float> Output : register(u1);
#ifndef DEPTH_FIELD_PLAIN_LINKS
RWTexture2D<float4> LinksOut : register(u2);
#endif

static const uint GO_ON = 0u;                               // from the values that are there
static const uint FROM_ZERO = 1u;
static const uint CORRECT = 2u;                             // with the coarser grid's correction added
static const uint FROM_COARSER = 3u;

struct CellLinks {
    float right, left, down, up, inverse;
};

CellLinks LinksFrom(LINKS_TEXTURE links, int2 p, uint2 grid, float4 sideways, float4 upright) {
    CellLinks k;
#ifdef DEPTH_FIELD_PLAIN_LINKS
    int2 last = (int2)grid - 1;
    float row = p.y == last.y ? sideways.w : sideways.z;
    float column = p.x == last.x ? upright.w : upright.z;
    k.right = p.x < last.x ? (p.x + 1 == last.x ? sideways.y : sideways.x) * row : 0.0f;
    k.left = p.x > 0 ? (p.x == last.x ? sideways.y : sideways.x) * row : 0.0f;
    k.down = p.y < last.y ? (p.y + 1 == last.y ? upright.y : upright.x) * column : 0.0f;
    k.up = p.y > 0 ? (p.y == last.y ? upright.y : upright.x) * column : 0.0f;
    k.inverse = 1.0f / (k.right + k.left + k.down + k.up + links[p]);
#else
    float4 here = links[p];
    k.right = here.x;
    k.down = here.y;
    k.left = links[p - int2(1, 0)].x;
    k.up = links[p - int2(0, 1)].y;
    k.inverse = here.w;
#endif
    return k;
}

CellLinks LinksOf(int2 p) {
    return LinksFrom(Links, p, size, across, down);
}

float FromCoarser(int2 p) {
    return Coarser.SampleLevel(Linear, ((float2)p + 0.5f) * 0.5f / (float2)coarse, 0.0f);
}

float Neighbour(int2 p) {
    return (mode == FROM_COARSER ? 0.0f : X[p]) + (mode == GO_ON ? 0.0f : FromCoarser(p));
}

[numthreads(8, 8, 1)]
void relax_main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(2u * id.x + ((id.y + parity) & 1u), id.y);
    if (any(p >= (int2)size)) return;
    CellLinks k = LinksOf(p);
    float sum = Wish[p];
    [branch] if (mode != FROM_ZERO) {
        sum += k.right * Neighbour(p + int2(1, 0)) + k.down * Neighbour(p + int2(0, 1));
        sum += k.left * Neighbour(p - int2(1, 0)) + k.up * Neighbour(p - int2(0, 1));
    }
    X[p] = sum * k.inverse;
}

// After both halves only the first one has anything left.
[numthreads(8, 8, 1)]
void residual_main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(2u * id.x + (id.y & 1u), id.y);
    if (any(p >= (int2)size)) {
        Output[id.xy] = 0.0f;
        return;
    }
    CellLinks k = LinksOf(p);
    Output[id.xy] = Wish[p] + k.right * X[p + int2(1, 0)] + k.down * X[p + int2(0, 1)] +
                    k.left * X[p - int2(1, 0)] + k.up * X[p - int2(0, 1)] - X[p] / k.inverse;
}

static const float TENT[4] = {0.25f, 0.75f, 0.75f, 0.25f};

[numthreads(8, 8, 1)]
void restrict_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= coarse)) return;
    float sum = 0.0f;
    [unroll] for (int j = 0; j < 4; ++j) {
        [unroll] for (int i = 0; i < 4; ++i) {
            int2 p = 2 * (int2)id.xy - 1 + int2(i, j);
            if (((i + j) & 1) == 0) sum += all(p >= 0) ? TENT[i] * TENT[j] * Left[int2(p.x >> 1, p.y)] : 0.0f;
        }
    }
    Output[id.xy] = sum;
}

// The right side itself on the coarser grid, for the way from coarse to fine.
[numthreads(8, 8, 1)]
void restrict_wish_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= coarse)) return;
    float sum = 0.0f;
    [unroll] for (int j = 0; j < 4; ++j) {
        [unroll] for (int i = 0; i < 4; ++i) sum += TENT[i] * TENT[j] * Wish[2 * (int2)id.xy + int2(i, j) - 1];
    }
    Output[id.xy] = sum;
}

[numthreads(8, 8, 1)]
void coarsen_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= coarse)) return;
    int2 p = 2 * (int2)id.xy;
#ifdef DEPTH_FIELD_PLAIN_LINKS
    Output[id.xy] = Links[p] + Links[p + int2(1, 0)] + Links[p + int2(0, 1)] + Links[p + int2(1, 1)];
#else
    // The way between two coarse cells: half of the inner link, the link between them, half of the
    // other inner link. A coarse cell with a single cell in it has no inner way.
    const float e = 1.0e-9f;
    const float none = 1.0e6f;
    int2 end = (int2)size;
    float right = 0.0f, below = 0.0f, tie = 0.0f;
    [unroll] for (int r = 0; r < 2; ++r) {
        int y = p.y + r;
        if (y < end.y && p.x + 2 < end.x) {
            float inner = Links[int2(p.x, y)].x;
            float other = p.x + 3 < end.x ? Links[int2(p.x + 2, y)].x : none;
            right += 1.0f / (0.5f / (inner + e) + 1.0f / (Links[int2(p.x + 1, y)].x + e) + 0.5f / (other + e));
        }
        int x = p.x + r;
        if (x < end.x && p.y + 2 < end.y) {
            float inner = Links[int2(x, p.y)].y;
            float other = p.y + 3 < end.y ? Links[int2(x, p.y + 2)].y : none;
            below += 1.0f / (0.5f / (inner + e) + 1.0f / (Links[int2(x, p.y + 1)].y + e) + 0.5f / (other + e));
        }
        tie += Links[p + int2(0, r)].z + Links[p + int2(1, r)].z;
    }
    LinksOut[id.xy] = float4(right, below, tie, 0.0f);
#endif
}

#ifndef DEPTH_FIELD_PLAIN_LINKS
[numthreads(8, 8, 1)]
void inverse_main(uint3 id : SV_DispatchThreadID) {
    int2 p = (int2)id.xy;
    float4 here = Links[p];
    here.w = 1.0f / max(here.x + here.y + Links[p - int2(1, 0)].x + Links[p - int2(0, 1)].y + here.z, 1.0e-12f);
    LinksOut[p] = here;
}
#endif

#define SMALL_CELLS 512
groupshared float small_x[SMALL_CELLS];

// Solves the coarsest grid to the end. Every thread keeps its own cell's links and wish.
void SolveSmall(uint i, uint2 grid, CellLinks k, float wish) {
    uint2 p = uint2(i % grid.x, i / grid.x);
    bool inside = i < min(grid.x * grid.y, SMALL_CELLS);
    small_x[i] = 0.0f;
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint turn = 0u; turn < DEPTH_FIELD_SMALL_TURNS; ++turn) {
        if (inside && ((p.x + p.y + turn) & 1u) == 0u) {
            float sum = wish;
            if (p.x + 1u < grid.x) sum += k.right * small_x[i + 1u];
            if (p.x > 0u) sum += k.left * small_x[i - 1u];
            if (p.y + 1u < grid.y) sum += k.down * small_x[i + grid.x];
            if (p.y > 0u) sum += k.up * small_x[i - grid.x];
            small_x[i] += 1.6f * (sum * k.inverse - small_x[i]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

// The coarsest grid alone.
[numthreads(SMALL_CELLS, 1, 1)]
void small_main(uint i : SV_GroupIndex) {
    int2 p = int2(i % size.x, i / size.x);
    CellLinks k = LinksOf(p);
    SolveSmall(i, size, k, Wish[p]);
    if (i < min(size.x * size.y, SMALL_CELLS)) X[p] = small_x[i];
}

// A whole visit to the two coarsest grids in one group, the same steps as the passes above: half a
// turn each on the finer one, what is left to the coarsest one, that solved, its answer added, and
// half a turn each again. The finer one has at most four times SMALL_CELLS.
#define PAIR_CELLS 2048
#define EACH_CELL(i, c) [unroll] for (uint c = 0u, i = lane; c < PAIR_CELLS / SMALL_CELLS; ++c, i += SMALL_CELLS)
groupshared float pair_x[PAIR_CELLS];
groupshared float pair_left[PAIR_CELLS];

float PairAround(uint i, CellLinks k) {
    uint2 p = uint2(i % size.x, i / size.x);
    float sum = 0.0f;
    if (p.x + 1u < size.x) sum += k.right * pair_x[i + 1u];
    if (p.y + 1u < size.y) sum += k.down * pair_x[i + size.x];
    if (p.x > 0u) sum += k.left * pair_x[i - 1u];
    if (p.y > 0u) sum += k.up * pair_x[i - size.x];
    return sum;
}

// The coarsest grid's answer between its cells.
float PairCorrection(int2 p) {
    int2 other = 2 * (p & 1) - 1, most = (int2)coarse - 1;
    int2 a = p >> 1, b = clamp(a + other, 0, most);
    int width = (int)coarse.x;
    return 0.75f * (0.75f * small_x[a.y * width + a.x] + 0.25f * small_x[a.y * width + b.x]) +
           0.25f * (0.75f * small_x[b.y * width + a.x] + 0.25f * small_x[b.y * width + b.x]);
}

[numthreads(SMALL_CELLS, 1, 1)]
void pair_main(uint lane : SV_GroupIndex) {
    uint count = min(size.x * size.y, PAIR_CELLS);
    CellLinks links[PAIR_CELLS / SMALL_CELLS];
    float wish[PAIR_CELLS / SMALL_CELLS];
    bool inside[PAIR_CELLS / SMALL_CELLS], first[PAIR_CELLS / SMALL_CELLS];
    EACH_CELL(a, ca) {
        int2 p = int2(a % size.x, a / size.x);
        links[ca] = LinksOf(p);
        wish[ca] = Wish[p];
        inside[ca] = a < count;
        first[ca] = ((p.x + p.y) & 1) == 0;
        pair_x[a] = !inside[ca] || mode == FROM_ZERO ? 0.0f : mode == FROM_COARSER ? FromCoarser(p) : X[p];
        pair_left[a] = 0.0f;
    }
    GroupMemoryBarrierWithGroupSync();
    EACH_CELL(b, cb) if (inside[cb] && first[cb]) pair_x[b] = (wish[cb] + PairAround(b, links[cb])) * links[cb].inverse;
    GroupMemoryBarrierWithGroupSync();
    EACH_CELL(c, cc) if (inside[cc] && !first[cc]) pair_x[c] = (wish[cc] + PairAround(c, links[cc])) * links[cc].inverse;
    GroupMemoryBarrierWithGroupSync();
    EACH_CELL(d, cd) if (inside[cd] && first[cd]) pair_left[d] = wish[cd] + PairAround(d, links[cd]) - pair_x[d] / links[cd].inverse;
    GroupMemoryBarrierWithGroupSync();

    int2 here = int2(lane % coarse.x, lane / coarse.x);
    float left = 0.0f;
    [unroll] for (int j = 0; j < 4; ++j) {
        [unroll] for (int i = 0; i < 4; ++i) {
            int2 p = 2 * here - 1 + int2(i, j);
            if (((i + j) & 1) == 0 && all(p >= 0) && all(p < (int2)size)) left += TENT[i] * TENT[j] * pair_left[p.y * (int)size.x + p.x];
        }
    }
    SolveSmall(lane, coarse, LinksFrom(CoarseLinks, here, coarse, coarse_across, coarse_down), left);

    EACH_CELL(e, ce) if (inside[ce] && first[ce]) pair_x[e] += PairCorrection(int2(e % size.x, e / size.x));
    GroupMemoryBarrierWithGroupSync();
    EACH_CELL(f, cf) if (inside[cf] && !first[cf]) pair_x[f] = (wish[cf] + PairAround(f, links[cf])) * links[cf].inverse;
    GroupMemoryBarrierWithGroupSync();
    EACH_CELL(g, cg) if (inside[cg]) {
        X[uint2(g % size.x, g / size.x)] = first[cg] ? (wish[cg] + PairAround(g, links[cg])) * links[cg].inverse : pair_x[g];
    }
}
