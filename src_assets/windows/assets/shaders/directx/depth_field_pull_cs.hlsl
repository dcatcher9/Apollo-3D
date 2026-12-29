// Sideways place of everything, the same in both eyes: near things are drawn a little wider, and
// at an outline the background comes in by as much as the eyes would otherwise uncover beside it.
//
// One equation over the picture, unknown m in cells:
//   inside surfaces a cell keeps its width, near things grow
//   links across an outline only pull: covering more than needed is free, an open strip is not
//   everything is loosely tied to its own place, and at the picture's sides both eyes stay filled
//
// It is solved from nothing on every picture, so what moves keeps the width it has standing still:
// first on a grid of a few hundred cells, then on ever finer ones up to every fourth cell. The last
// answers are touched up on every second cell and in full.
//
// The depth beside an outline trembles, and all that lies around would sway with it, in both eyes
// alike. So where the answer has moved by less than a few cells over a wide place it follows
// slowly; where it has moved further it follows at once. The place up and down goes the same way.
//
//   gaps_main       in a gap between two near things at most a quarter of its width may be pulled
//                   away, and behind a thing no more than what it hides
//   sides_main      how far the picture has to reach beyond its own two sides
//   equation_main   link right (-1: outline), link down, wanted step right, tie
//   coarser_main    the same on a grid half as fine
//   system_main     a coarser grid's answer on this grid, and which outline links hold with it
//   add_main        links of the still coarser grids
//   relax_main, rest_main   rounds down to the coarsest grid and back
//   pair_main, small_main   the two coarsest grids in one go, the coarsest one alone
//   wide_main, steady_main   how far the answer is from what was used last, what is used now
//   finish_main, sweep_main   back on the finer grids
#include "include/depth_field_warp.hlsl"

Texture2D<float> Gaps : register(t3);
Texture2D<float> Sides : register(t4);                      // two columns: left, right side per row, in cells
Texture2D<float4> Equation : register(t5);
Texture2D<float4> CoarseEquation : register(t6);
Texture2D<float> Wish : register(t7);                       // wide_main: what was used last; steady_main: how far from it
Texture2D<float> Answer : register(t8);                     // a coarser grid's or this one's

SamplerState Linear : register(s0);

RWTexture2D<float> X : register(u0);
RWTexture2D<float4> EquationOut : register(u1);
RWTexture2D<float> Output : register(u2);

static const float REACH = 130.0f;                          // what is pulled in comes from about this far
static const float KEPT_OF_A_GAP = 0.75f;
static const float SLACK = 0.02f;                           // a link lets go beyond this
static const float LOOSE = 1.0e-4f;
static const float WIDE_CHANGE = 6.0f;                      // cells: from here on the answer is followed at once
static const float OUTLINE_FROM = 0.6f;                     // cells from one cell to the next: from here on an outline,
static const float OUTLINE_TO = 1.2f;                       // from here on nothing else. A round rim stays below
static const uint ALL_HELD = 1u;                            // modes of system_main: the coarsest grid, which starts from nothing
static const uint ONCE_MORE = 2u;                           // from this grid's own answer
static const uint LAST_SWEEP = 1u;                          // mode of sweep_main

// --- gaps ---------------------------------------------------------------------------------------

#define LINE_LIMIT 2080
#define LINE_THREADS 512
#define TREE_LEVELS 12
#define EACH_CELL(i, count) [loop] for (uint i = thread; i < count; i += LINE_THREADS)
static const float NEARER = 1.5f;                           // cells
static const int BESIDE = 8;                                // how far around an outline its two levels are looked for
static const float NOTHING = -1.0e6f;
// A row and above it the larger of every two, of every four and so on.
groupshared float tree[2 * LINE_LIMIT + 16];
groupshared float allowed[LINE_LIMIT];

struct TreeShape {
    uint begin[TREE_LEVELS];
    uint count[TREE_LEVELS];
};

TreeShape ShapeOfTree() {
    TreeShape shape;
    uint begin = 0u;
    uint count = min(cells.x, (uint)LINE_LIMIT);
    [unroll] for (uint level = 0u; level < TREE_LEVELS; ++level) {
        shape.begin[level] = begin;
        shape.count[level] = count;
        begin += count;
        count = (count + 1u) >> 1;
    }
    return shape;
}

// Fills the tree with a row; sign -1 turns it upside down, and the lower ones are found.
void PlantTree(uint thread, TreeShape shape, int y, float sign) {
    EACH_CELL(a, shape.count[0]) tree[a] = sign * Widened(int2(a, y)) * (float)cells.x;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint level = 1u; level < TREE_LEVELS; ++level) {
        EACH_CELL(b, shape.count[level]) {
            uint below = shape.begin[level - 1u] + 2u * b;
            tree[shape.begin[level] + b] = max(tree[below], 2u * b + 1u < shape.count[level - 1u] ? tree[below + 1u] : NOTHING);
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

// The next cell in one direction that stands higher than `height`, or -1.
int NextHigher(TreeShape shape, uint x, float height, bool leftwards) {
    uint level = 0u;
    uint i = x;
    bool found = false;
    [loop] while (level < TREE_LEVELS && !found && (leftwards ? i > 0u : i + 1u < shape.count[level])) {
        // Only one of the two cells below a common one has its neighbour in this direction beside it.
        if (((i & 1u) != 0u) == leftwards) {
            uint beside = leftwards ? i - 1u : i + 1u;
            if (tree[shape.begin[level] + beside] > height) {
                i = beside;
                found = true;
            }
        }
        if (!found) {
            i >>= 1;
            ++level;
        }
    }
    if (!found) return -1;
    [loop] while (level > 0u) {
        --level;
        uint closer = 2u * i + (leftwards ? 1u : 0u);
        uint other = 2u * i + (leftwards ? 0u : 1u);
        bool take = closer < shape.count[level] && tree[shape.begin[level] + closer] > height;
        i = take ? closer : other;
    }
    return (int)i;
}

float HighestFrom(uint place, bool leftwards, uint count) {
    float highest = NOTHING;
    [unroll] for (int k = 0; k < 8; ++k) {
        int i = (int)place + (leftwards ? -k : k);
        if (i >= 0 && i < (int)count) highest = max(highest, tree[i]);
    }
    return highest;
}

[numthreads(LINE_THREADS, 1, 1)]
void gaps_main(uint thread : SV_GroupIndex, uint3 group : SV_GroupID) {
    int y = (int)group.x;
    TreeShape shape = ShapeOfTree();
    uint count = shape.count[0];
    PlantTree(thread, shape, y, 1.0f);
    EACH_CELL(c, count) {
        float share = 1.0f;
        // Only outlines ask for this, and they look three cells around.
        bool outline = false;
        [unroll] for (int k = -4; k < 4; ++k) {
            int i = (int)c + k;
            if (i >= 0 && i + 1 < (int)count) outline = outline || abs(tree[i + 1] - tree[i]) > OUTLINE_FROM;
        }
        [branch] if (outline) {
            float height = tree[c];
            int left = NextHigher(shape, c, height + NEARER, true);
            int right = NextHigher(shape, c, height + NEARER, false);
            if (left >= 0 && right >= 0) {
                float gap = (float)(right - left - 1);
                float depth = max(min(HighestFrom((uint)left, true, count), HighestFrom((uint)right, false, count)) - height, NEARER);
                share = saturate((1.0f - KEPT_OF_A_GAP) * gap / (2.0f * depth));
            }
        }
        allowed[c] = share;
    }
    GroupMemoryBarrierWithGroupSync();
    // What lies behind a thing is as wide as the thing. When both sides have come in by half of
    // that, they meet: a pen hides less than a hand, however near it is.
    PlantTree(thread, shape, y, -1.0f);
    EACH_CELL(e, count) {
        float far_level = tree[e], near_level = tree[e];
        [unroll] for (int k = 1; k <= BESIDE; ++k) {
            float before = tree[max((int)e - k, 0)], after = tree[min((int)e + k, (int)count - 1)];
            far_level = max(far_level, max(before, after));
            near_level = min(near_level, min(before, after));
        }
        float jump = far_level - near_level, middle = 0.5f * (far_level + near_level);
        [branch] if (jump > OUTLINE_FROM && tree[e] < middle) {
            int left = NextHigher(shape, e, middle, true);
            int right = NextHigher(shape, e, middle, false);
            if (left >= 0 && right >= 0) allowed[e] = min(allowed[e], saturate(0.5f * (float)(right - left - 1) / jump));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    EACH_CELL(d, count) {
        float least = 1.0f;
        [unroll] for (int k = -3; k <= 3; ++k) {
            int i = (int)d + k;
            if (i >= 0 && i < (int)count) least = min(least, allowed[i]);
        }
        Output[uint2(d, y)] = least;
    }
}

// --- sides --------------------------------------------------------------------------------------

groupshared float side_rows[2][LINE_LIMIT];

[numthreads(LINE_THREADS, 1, 1)]
void sides_main(uint thread : SV_GroupIndex, uint3 group : SV_GroupID) {
    bool right_side = group.x != 0u;
    uint count = min(cells.y, (uint)LINE_LIMIT);
    int column = right_side ? (int)cells.x - 1 : 0;
    EACH_CELL(a, count) side_rows[0][a] = abs(Widened(int2(column, a))) * (float)cells.x;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint turn = 0u; turn < 12u; ++turn) {
        uint from = turn & 1u;
        uint hop = 1u << turn;
        EACH_CELL(b, count) {
            float value = side_rows[from][b];
            if (b >= hop) value = max(value, side_rows[from][b - hop] - 0.02f * (float)hop);
            if (b + hop < count) value = max(value, side_rows[from][b + hop] - 0.02f * (float)hop);
            side_rows[1u - from][b] = value;
        }
        GroupMemoryBarrierWithGroupSync();
    }
    EACH_CELL(c, count) {
        float sum = 0.0f, weights = 0.0f;
        [loop] for (int k = -90; k <= 90; ++k) {
            float weight = exp(-0.5f * (float)(k * k) / 900.0f);
            sum += weight * side_rows[0][(uint)clamp((int)c + k, 0, (int)count - 1)];
            weights += weight;
        }
        // Half of it: the other half is left to the picture's edge.
        Output[uint2(group.x, c)] = (right_side ? 0.5f : -0.5f) * sum / weights;
    }
}

// --- equation -----------------------------------------------------------------------------------

[numthreads(8, 8, 1)]
void equation_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= cells)) return;
    int2 p = (int2)id.xy;
    bool has_right = p.x + 1 < (int)cells.x;
    bool has_down = p.y + 1 < (int)cells.y;
    float far_shift = DepthFieldFarShift(State[0].page);
    float top = FirmnessTop();
    float here = Widened(p), right = Widened(p + int2(1, 0)), below = Widened(p + int2(0, 1));
    float near_here = Nearness(here, far_shift);
    float near_right = Nearness(right, far_shift);
    float firm = Firmness(near_here, top);

    float4 e = 0.0f;
    if (has_right) {
        float jump = abs(right - here) * (float)cells.x;
        float outline = DepthFieldStep(OUTLINE_FROM, OUTLINE_TO, jump);
        float strip = jump * outline * min(Gaps[p], Gaps[p + int2(1, 0)]);
        bool one_sided = strip > 0.2f;
        e.x = one_sided ? -1.0f : 0.5f * (firm + Firmness(near_right, top));
        e.z = one_sided ? -strip : 0.5f * GROWTH * (near_here + near_right) * (1.0f - outline) - strip;
    }
    if (has_down) {
        float jump = abs(below - here) * (float)cells.x;
        e.y = max(1.0f - DepthFieldStep(1.2f, 2.4f, jump), 0.002f) * 0.5f * (firm + Firmness(Nearness(below, far_shift), top));
    }
    e.w = firm / (REACH * REACH);
    EquationOut[p] = e;
}

// The way between two coarse cells: half of the inner link, the link between them, half of the
// other inner link; what all of it wants adds up. A cell beyond an odd edge has no inner way.
float LinkRight(int2 p) {
    if (p.x + 1 >= (int)size.x) return 1.0e6f;
    float k = Equation[p].x;
    return k < 0.0f ? 1.0f : k;
}

float LinkDown(int2 p) {
    return p.y + 1 >= (int)size.y ? 1.0e6f : Equation[p].y;
}

[numthreads(8, 8, 1)]
void coarser_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= coarse)) return;
    const float e = 1.0e-9f;
    int2 p = 2 * (int2)id.xy;
    int2 end = (int2)size;
    bool has_right = id.x + 1u < coarse.x;
    bool has_down = id.y + 1u < coarse.y;
    float link = 0.0f, pull = 0.0f, below = 0.0f, tie = 0.0f;
    float2 inner = 0.0f, outer = 0.0f;
    bool one_sided = false;
    [unroll] for (int r = 0; r < 2; ++r) {
        int2 row = p + int2(0, r);
        float4 a = Equation[row], b = Equation[row + int2(1, 0)], c = Equation[row + int2(2, 0)];
        if (has_right && row.y < end.y) {
            float way = 1.0f / (0.5f / (LinkRight(row) + e) + 1.0f / (LinkRight(row + int2(1, 0)) + e) + 0.5f / (LinkRight(row + int2(2, 0)) + e));
            link += way;
            pull += way * (0.5f * a.z + b.z + 0.5f * c.z);
            one_sided = one_sided || a.x < 0.0f || b.x < 0.0f || c.x < 0.0f;
        }
        int2 column = p + int2(r, 0);
        if (has_down && column.x < end.x) {
            below += 1.0f / (0.5f / (LinkDown(column) + e) + 1.0f / (LinkDown(column + int2(0, 1)) + e) + 0.5f / (LinkDown(column + int2(0, 2)) + e));
        }
        tie += a.w + b.w;
        int y = min(row.y, end.y - 1);
        inner[r] = Equation[int2(0, y)].z;
        outer[r] = (end.x & 1) == 0 ? Equation[int2(end.x - 2, y)].z : 0.0f;
    }
    float wanted = pull / max(link, 1.0e-12f);
    EquationOut[id.xy] = float4(one_sided && wanted < -0.2f ? -link : link, below, wanted, tie);
    if (id.x == 0u) {
        // The outermost coarse cell stands in the middle of two: half a step inside the side.
        int first = p.y, second = min(p.y + 1, end.y - 1);
        Output[uint2(0u, id.y)] = 0.5f * (Sides[int2(0, first)] + Sides[int2(0, second)]) + 0.25f * (inner.x + inner.y);
        Output[uint2(1u, id.y)] = 0.5f * (Sides[int2(1, first)] + Sides[int2(1, second)]) - 0.25f * (outer.x + outer.y);
    }
}

// --- rounds on the quarter grid -----------------------------------------------------------------

// Weight of a link, and weight times wanted step.
float2 InUse(float4 e, bool held) {
    return e.x < 0.0f ? (held ? float2(1.0f, e.z) : float2(LOOSE, 0.0f)) : float2(e.x, e.x * e.z);
}

// Links to the right and left as used, the grid's own link down, the ties, and the right side.
void WriteSystem(int2 p, float2 right, float2 left, float2 left_side, float2 right_side) {
    float4 here = Equation[p];
    float tie = here.w;
    float wish = left.y - right.y;
    if (p.x == 0) {
        tie += left_side.x;
        wish += left_side.x * left_side.y;
    }
    if (p.x + 1 == (int)size.x) {
        tie += right_side.x;
        wish += right_side.x * right_side.y;
    }
    EquationOut[p] = float4(right.x, here.y, tie, 1.0f / max(tie + right.x + left.x + here.y + Equation[p - int2(0, 1)].y, 1.0e-12f));
    Output[p] = wish;
}

// The value of the coarser cell, and half of the wanted inner step to either side.
float FromCoarser(int2 p) {
    return Answer[p >> 1] + ((p.x & 1) != 0 ? 0.5f : -0.5f) * Equation[int2(p.x & ~1, p.y)].z;
}

float Value(int2 p) {
    return mode == ALL_HELD ? 0.0f : mode == ONCE_MORE ? Answer[p] : FromCoarser(p);
}

[numthreads(8, 8, 1)]
void system_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 p = (int2)id.xy;
    int2 before = p - int2(1, 0), after = p + int2(1, 0);
    bool all_held = mode == ALL_HELD;
    float4 here = Equation[p], left = Equation[before];
    float x = Value(p), first = Sides[int2(0, p.y)], last = Sides[int2(1, p.y)];
    WriteSystem(p, InUse(here, all_held || Value(after) - x > here.z - SLACK),
                p.x > 0 ? InUse(left, all_held || x - Value(before) > left.z - SLACK) : 0.0f,
                float2(all_held || x > first - SLACK ? 1.0f : 0.0f, first), float2(all_held || x < last + SLACK ? 1.0f : 0.0f, last));
    X[p] = x;
}

// A link to the next coarser cell. Among links as firm as itself a step spreads over two cells, so
// it counts half; where it is the weak one the whole step stays on it.
float Across(float inner, float between, float other) {
    return between * max(1.0f / (1.0f + 0.5f * between * (1.0f / max(inner, 1.0e-9f) + 1.0f / max(other, 1.0e-9f))), 0.5f);
}

// Four cells become one that moves as a whole.
float3 Together(int2 p) {
    if (any(p < 0)) return 0.0f;
    int2 f = 2 * p;
    float4 a = Equation[f], b = Equation[f + int2(1, 0)], c = Equation[f + int2(0, 1)], d = Equation[f + int2(1, 1)];
    return float3(Across(a.x, b.x, Equation[f + int2(2, 0)].x) + Across(c.x, d.x, Equation[f + int2(2, 1)].x),
                  Across(a.y, c.y, Equation[f + int2(0, 2)].y) + Across(b.y, d.y, Equation[f + int2(1, 2)].y), a.z + b.z + c.z + d.z);
}

[numthreads(8, 8, 1)]
void add_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= coarse)) return;
    int2 p = (int2)id.xy;
    float3 here = Together(p);
    float sum = here.z + here.x + here.y + Together(p - int2(1, 0)).x + Together(p - int2(0, 1)).y;
    EquationOut[p] = float4(here, 1.0f / max(sum, 1.0e-12f));
}

static const uint GO_ON = 0u;                               // from the values that are there
static const uint FROM_ZERO = 1u;
static const uint CORRECT = 2u;                             // with the coarser grid's correction added

float Neighbour(int2 p) {
    return X[p] + (mode == CORRECT ? Answer[p >> 1] : 0.0f);
}

[numthreads(8, 8, 1)]
void relax_main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(2u * id.x + ((id.y + parity) & 1u), id.y);
    if (any(p >= (int2)size)) return;
    float4 k = Equation[p];
    float sum = Wish[p];
    [branch] if (mode != FROM_ZERO) {
        sum += k.x * Neighbour(p + int2(1, 0)) + k.y * Neighbour(p + int2(0, 1)) +
               Equation[p - int2(1, 0)].x * Neighbour(p - int2(1, 0)) + Equation[p - int2(0, 1)].y * Neighbour(p - int2(0, 1));
    }
    X[p] = sum * k.w;
}

float RestAt(int2 p) {
    if (any(p >= (int2)size)) return 0.0f;
    float4 k = Equation[p];
    return Wish[p] + k.x * X[p + int2(1, 0)] + k.y * X[p + int2(0, 1)] + Equation[p - int2(1, 0)].x * X[p - int2(1, 0)] +
           Equation[p - int2(0, 1)].y * X[p - int2(0, 1)] - X[p] / k.w;
}

// Only one half of the chequerboard has any rest left.
[numthreads(8, 8, 1)]
void rest_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= coarse)) return;
    int2 p = 2 * (int2)id.xy;
    Output[id.xy] = RestAt(p) + RestAt(p + 1);
}

#define SMALL_CELLS 512
#define SMALL_TURNS 52u
groupshared float small_x[SMALL_CELLS];

struct CellLinks {
    float right, down, left, up, inverse;
};

CellLinks LinksFrom(Texture2D<float4> system, int2 p) {
    float4 here = system[p];
    CellLinks k;
    k.right = here.x;
    k.down = here.y;
    k.left = system[p - int2(1, 0)].x;
    k.up = system[p - int2(0, 1)].y;
    k.inverse = here.w;
    return k;
}

// Solves the coarsest grid to the end. Every thread keeps its own cell's links and wish.
void SolveSmall(uint i, uint2 grid, CellLinks k, float wish) {
    uint2 p = uint2(i % grid.x, i / grid.x);
    bool inside = i < min(grid.x * grid.y, SMALL_CELLS);
    small_x[i] = 0.0f;
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint turn = 0u; turn < SMALL_TURNS; ++turn) {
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
    CellLinks k = LinksFrom(Equation, p);
    SolveSmall(i, size, k, Wish[p]);
    if (i < min(size.x * size.y, SMALL_CELLS)) X[p] = small_x[i];
}

// A whole visit to the two coarsest grids in one group, the same steps as the passes above: two
// turns on the finer one, what is left to the coarsest one, that solved, its answer added, and two
// turns again. The finer one has at most four times SMALL_CELLS.
#define PAIR_CELLS 2048
#define EACH_PAIR_CELL(i, c) [unroll] for (uint c = 0u, i = lane; c < PAIR_CELLS / SMALL_CELLS; ++c, i += SMALL_CELLS)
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

[numthreads(SMALL_CELLS, 1, 1)]
void pair_main(uint lane : SV_GroupIndex) {
    uint count = min(size.x * size.y, PAIR_CELLS);
    CellLinks links[PAIR_CELLS / SMALL_CELLS];
    float wish[PAIR_CELLS / SMALL_CELLS];
    bool inside[PAIR_CELLS / SMALL_CELLS], first[PAIR_CELLS / SMALL_CELLS];
    EACH_PAIR_CELL(a, ca) {
        int2 p = int2(a % size.x, a / size.x);
        links[ca] = LinksFrom(Equation, p);
        wish[ca] = Wish[p];
        inside[ca] = a < count;
        first[ca] = ((p.x + p.y) & 1) == 0;
        pair_x[a] = !inside[ca] || mode == FROM_ZERO ? 0.0f : X[p];
        pair_left[a] = 0.0f;
    }
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint before = 0u; before < 4u; ++before) {
        EACH_PAIR_CELL(b, cb) if (inside[cb] && first[cb] == ((before & 1u) == 0u)) pair_x[b] = (wish[cb] + PairAround(b, links[cb])) * links[cb].inverse;
        GroupMemoryBarrierWithGroupSync();
    }
    EACH_PAIR_CELL(c, cc) if (inside[cc] && first[cc]) pair_left[c] = wish[cc] + PairAround(c, links[cc]) - pair_x[c] / links[cc].inverse;
    GroupMemoryBarrierWithGroupSync();

    int2 here = int2(lane % coarse.x, lane / coarse.x), low = 2 * here, high = low + 1;
    float left = all(low < (int2)size) ? pair_left[low.y * (int)size.x + low.x] : 0.0f;
    if (all(high < (int2)size)) left += pair_left[high.y * (int)size.x + high.x];
    SolveSmall(lane, coarse, LinksFrom(CoarseEquation, here), left);

    EACH_PAIR_CELL(d, cd) if (inside[cd] && first[cd]) pair_x[d] += small_x[(d / size.x / 2u) * coarse.x + (d % size.x) / 2u];
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint after = 0u; after < 4u; ++after) {
        EACH_PAIR_CELL(e, ce) if (inside[ce] && first[ce] == ((after & 1u) != 0u)) pair_x[e] = (wish[ce] + PairAround(e, links[ce])) * links[ce].inverse;
        GroupMemoryBarrierWithGroupSync();
    }
    EACH_PAIR_CELL(f, cf) if (inside[cf]) X[uint2(f % size.x, f / size.x)] = pair_x[f];
}

// --- steady --------------------------------------------------------------------------------------

// Means over 8 x 8 cells of this grid.
[numthreads(8, 8, 1)]
void wide_main(uint3 id : SV_DispatchThreadID) {
    uint2 begin = 8u * id.xy;
    if (any(begin >= size)) return;
    uint2 end = min(begin + 8u, size);
    float sum = 0.0f;
    [loop] for (uint y = begin.y; y < end.y; ++y) {
        [loop] for (uint x = begin.x; x < end.x; ++x) sum += Answer[uint2(x, y)] - Wish[uint2(x, y)];
    }
    uint2 part = end - begin;
    Output[id.xy] = sum / (float)(part.x * part.y);
}

// What is held back is as smooth as those means, so nothing old stays beside an outline. Another
// scene or another setting is simply taken.
[numthreads(8, 8, 1)]
void steady_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    float held = 0.0f;
    DepthFieldState last = State[0];
    [branch] if (last.fresh == 0u && last.in_front == in_front && last.behind == behind && last.window == window) {
        float2 tiles = (float2)((size + 7u) / 8u);
        float change = Wish.SampleLevel(Linear, ((float2)id.xy + 0.5f) / (8.0f * tiles), 0.0f);
        if (DepthFieldNumber(change)) held = change * exp(-last.elapsed / 0.4f) * (1.0f - DepthFieldStep(0.0f, WIDE_CHANGE, abs(change)));
    }
    X[id.xy] = Answer[id.xy] - held;
}

// --- back to the finer grids ---------------------------------------------------------------------

[numthreads(8, 8, 1)]
void finish_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 p = (int2)id.xy;
    int2 before = p - int2(1, 0);
    float4 here = Equation[p], left = Equation[before];
    float x = FromCoarser(p);
    // Beside a slanted outline the coarser answer mixes both sides of it, so it cannot tell which
    // links hold. Here every outline link does.
    float2 a = InUse(here, true), b = InUse(left, true);
    float tie = here.w;
    float wish = b.y - a.y;
    float side = Sides[int2(0, p.y)];
    if (p.x == 0 && x > side - SLACK) {
        tie += 1.0f;
        wish += side;
    }
    side = Sides[int2(1, p.y)];
    if (p.x + 1 == (int)size.x && x < side + SLACK) {
        tie += 1.0f;
        wish += side;
    }
    X[p] = x;
    EquationOut[p] = float4(a.x, here.y, wish, 1.0f / max(tie + a.x + b.x + here.y + Equation[p - int2(0, 1)].y, 1.0e-12f));
}

// Steps half as long again carry an outline's correction over the rows around it in a few sweeps;
// the last sweep steps as far as the equation says.
[numthreads(8, 8, 1)]
void sweep_main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(2u * id.x + ((id.y + parity) & 1u), id.y);
    if (any(p >= (int2)size)) return;
    float4 k = Equation[p];
    float answer = (k.z + k.x * X[p + int2(1, 0)] + k.y * X[p + int2(0, 1)] + Equation[p - int2(1, 0)].x * X[p - int2(1, 0)] +
                    Equation[p - int2(0, 1)].y * X[p - int2(0, 1)]) * k.w;
    X[p] = lerp(X[p], answer, mode == LAST_SWEEP ? 1.0f : 1.5f);
}
