// Sideways place of everything, the same in both eyes: near things are drawn a little wider, and
// at an outline the background comes in by as much as the eyes would otherwise uncover beside it.
//
// One equation over the picture, unknown m in cells:
//   inside surfaces a cell keeps its width, near things grow
//   links across an outline only pull: covering more than needed is free, an open strip is not
//   everything is loosely tied to its own place, and at the picture's sides both eyes stay filled
//
// It is solved from nothing on every picture (depth_field_solve_cs.hlsl), so what moves keeps the
// width it has standing still: first on a grid of a few hundred cells, then on ever finer ones up to
// every fourth cell. The last answer is touched up on every second cell and in full.
//
//   gaps_main       which share of its strip an outline gets: of a gap between two near things a
//                   quarter can be pulled away, and behind a thing lies no more than what it hides
//   sides_main      how far the picture has to reach beyond its own two sides
//   equation_main   link right, link down, wanted step right, tie
//   coarser_main    the same on a grid half as fine
//   system_main     which outline links and sides hold with an answer, and what is then to be solved
#include "include/depth_field_warp.hlsl"

Texture2D<float> Gaps : register(t3);
Texture2D<float> Sides : register(t4);                      // two columns: left, right side per row, in cells
Texture2D<float4> Equation : register(t5);
Texture2D<float4> Reference : register(t6);                 // shared derivative targets
Texture2D<float> Answer : register(t7);                     // a coarser grid's or this one's

SamplerState Linear : register(s0);

RWTexture2D<float> X : register(u0);
RWTexture2D<float4> EquationOut : register(u1);
RWTexture2D<float> Output : register(u2);

static const float OF_A_GAP = 0.25f;                        // of its width, from both sides together
static const float PULLED_BY = 6.0f;                        // % of the width: more bends what lies behind too much
static const float SLACK = 0.02f;                           // a link lets go beyond this
static const float OUTLINE_FROM = 0.6f;                     // cells from one cell to the next: from here on an outline,
static const float OUTLINE_TO = 1.2f;                       // from here on nothing else. A round rim stays below
static const uint FROM_NOTHING = 0u;                        // modes of system_main: every link holds,
static const uint FROM_VALUES = 1u;                         // this grid's answer decides (with 2 the coarser's),
static const uint ON_FINER = 4u;                            // or every outline link holds, because beside a
                                                            // slanted outline the coarser answer mixes both sides

// --- gaps ---------------------------------------------------------------------------------------

#define LINE_LIMIT 2080
#define LINE_THREADS 256
#define SLOTS ((LINE_LIMIT + LINE_THREADS - 1) / LINE_THREADS)
#define EACH_CELL(i, count) [loop] for (uint i = thread; i < count; i += LINE_THREADS)
groupshared float2 peaks[LINE_LIMIT];  // maximum of shift and of its negative
groupshared uint asked[LINE_LIMIT];
groupshared uint row_max_abs_shift;

// What an outline asks for against what there is. In the fourth power: little of it changes nothing,
// and an outline that asks for more and more comes closer and closer to all there is.
float Asked(float strip, float most) {
    float share = strip / most;
    return share * share * share * share;
}

// Walk in the direction of increasing parallax for each eye. Only a
// disconnected surface can expose an interval. The first cell crossing
// that interval in source order owns the edge, even if a different
// layer is the closest projected endpoint.
// Restrict the negative search by the shift span, and the positive
// search by twice that bound to allow intervening layers to fold back.
void MeasureUncovered(int i, int n, int dir, int radius) {
    float s = peaks[i].x;
    int ahead = i + dir;
    if (ahead >= 0 && ahead < n && abs(peaks[clamp(ahead, 0, n - 1)].x - s) <= OUTLINE_FROM) return;
    int start = max(-radius, dir > 0 ? -i : i+1-n);
    int stop  = min( 2*radius, dir > 0 ? n-1-i : i);
    float nearest = 1.0e9f, prior = 0.0f;
    int owner = -1;
    // Test the exposed end at i against *every* layer that can reach it.
    // d is the distance of a projected centre from this projected centre.
    [loop] for (int k=start; k<=stop; ++k) {
        int j = i + k*dir;
        float v = peaks[j].x;
        float d = k + (v - s);
        if (d > 0.0f) {
            if (d <= 1.0f || (k > start && abs(v - prior) <= OUTLINE_FROM && (k-1) + (prior-s) <= 0.0f)) return;
            if (owner < 0) owner = j;
            nearest = min(nearest, d);
        } else if (k>0 && d == 0.0f) return;
        if (k - radius > nearest) break;
        prior = v;
    }
    if (owner >= 0) {
        int edge = owner - (dir>0 ? 1 : 0);
        if (edge >= 0 && edge+1<n) InterlockedAdd(asked[edge], (uint)round((nearest-1.0f)*65536.0f));
    }
}

[numthreads(LINE_THREADS, 1, 1)]
void gaps_main(uint thread : SV_GroupIndex, uint3 group : SV_GroupID) {
    int y = (int)group.x;
    uint count = min(cells.x, (uint)LINE_LIMIT);
    float height[SLOTS], budget[SLOTS];
    uint slot = 0u;
    if (thread == 0u) row_max_abs_shift = 0u;
    float magnitude = 0.0f;
    EACH_CELL(index, count) {
        float h = Widened(int2(index, y)) * (float)cells.x;
        height[slot] = h;
        budget[slot++] = 0.0f;
        peaks[index] = float2(h, -h);
        magnitude = max(magnitude, abs(h));
    }
    GroupMemoryBarrierWithGroupSync();
    InterlockedMax(row_max_abs_shift, asuint(magnitude));

    // At radius r the opposing peaks bound a gap or an occluder at
    // most 2*r-1 cells wide. Use the largest demand / available width
    // over nested supports. Both signs use exactly the same stencil.
    // The largest useful radius is floor((LINE_LIMIT-1)/2) = 1039.
    // Each window starts at its index and extends r cells to the right.
    [unroll] for (uint level = 0u; level < 11u; ++level) {
        uint r = 1u << level;
        float2 next[SLOTS];
        slot = 0u;
        EACH_CELL(i, count) {
            float h = height[slot];
            float2 left = peaks[i > r ? i - r : 0u];
            float2 right = peaks[min(i + 1u, count - 1u)];
            float2 jump = max(0.0f, min(left, right) - float2(h, -h));
            // Require both windows to fit for a symmetric comparison.
            if (min(i, count - 1u - i) < r) jump = 0.0f;
            float2 ratio = 2.0f * jump / (float)(2u * r - 1u);
            ratio.x /= OF_A_GAP;
            float2 square = ratio * ratio;
            budget[slot] = max(budget[slot], dot(square, square));
            next[slot++] = max(peaks[i], peaks[min(i + r, count - 1u)]);
        }
        GroupMemoryBarrierWithGroupSync();
        slot = 0u;
        EACH_CELL(dest, count) peaks[dest] = next[slot++];
        GroupMemoryBarrierWithGroupSync();
    }
    slot = 0u;
    EACH_CELL(c, count) {
        peaks[c] = float2(height[slot], -height[slot]);
        asked[c] = asuint(budget[slot++]);
    }
    GroupMemoryBarrierWithGroupSync();
    float deep = Asked(SceneDepth(in_front + behind), PULLED_BY);
    float weight[SLOTS];
    slot = 0u;
    EACH_CELL(d, count) {
        float most = 0.0f;
        [unroll] for (int k = -3; k <= 4; ++k) {
            int i = (int)d + k;
            if (i >= 0 && i < (int)count) most = max(most, asfloat(asked[i]));
        }
        weight[slot++] = rsqrt(sqrt(1.0f + most + deep));
    }
    GroupMemoryBarrierWithGroupSync();
    EACH_CELL(a, count) asked[a] = 0u;
    GroupMemoryBarrierWithGroupSync();
    int radius = (int)ceil(2.0f * asfloat(row_max_abs_shift)) + 2;
    EACH_CELL(b, count) {
        MeasureUncovered((int)b, (int)count, 1, radius);
        MeasureUncovered((int)b, (int)count, -1, radius);
    }
    GroupMemoryBarrierWithGroupSync();
    slot = 0u;
    EACH_CELL(j, count) {
        float opened = asked[j] / 65536.0f;
        Output[uint2(j, y)] = opened * weight[slot++];
    }
}

// --- sides --------------------------------------------------------------------------------------

[numthreads(LINE_THREADS, 1, 1)]
void sides_main(uint thread : SV_GroupIndex, uint3 group : SV_GroupID) {
    bool right_side = group.x != 0u;
    uint count = min(cells.y, (uint)LINE_LIMIT);
    int column = right_side ? (int)cells.x - 1 : 0;
    EACH_CELL(a, count) {
        // Share this row's stereo step with the existing edge taper.
        // Let the placement solve handle continuity between rows.
        float shift = abs(Widened(int2(column, a))) * (float)cells.x;
        Output[uint2(group.x, a)] = (right_side ? 0.5f : -0.5f) * shift;
    }
}

// --- equation -----------------------------------------------------------------------------------

float HorizontalTarget(int2 p) {
    float2 at = (float2)p + float2(1.0f, 0.5f);
    float2 extent = 4.0f * (float2)((cells + 3u) / 4u);
    return Reference.SampleLevel(Linear, at / extent, 0.0f).x;
}

[numthreads(8, 8, 1)]
void equation_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= cells)) return;
    int2 p = (int2)id.xy;
    float far_shift = DepthFieldFarShift(State[0].page);
    float top = FirmnessTop();
    float here = Widened(p), right = Widened(p + int2(1, 0)), below = Widened(p + int2(0, 1));
    float firm = Firmness(DepthFieldNearness(here, far_shift), top);
    bool has_right = p.x + 1 < (int)cells.x;
    bool has_down = p.y + 1 < (int)cells.y;
    float4 e = 0.0f;
    if (has_right) {
        float jump = abs(right - here) * (float)cells.x;
        float outline = DepthFieldStep(OUTLINE_FROM, OUTLINE_TO, jump);
        float strip = outline * min(jump, Gaps[p]);
        // Match the corrected horizontal derivative on surfaces, closing only the remaining gap.
        float stiffness = 0.5f * (firm + Firmness(DepthFieldNearness(right, far_shift), top));
        e.x = lerp(2.0f * stiffness, 1.0f, outline);
        e.z = (1.0f - outline) * HorizontalTarget(p) - strip;
    }
    if (has_down) {
        float jump = abs(below - here) * (float)cells.x;
        float link = 0.5f * (firm + Firmness(DepthFieldNearness(below, far_shift), top));
        e.y = 2.0f * max(1.0f - DepthFieldStep(1.2f, 2.4f, jump), 0.002f) * link;
    }
    e.w = 2.0f * PlacementTie(firm, GROWTH_REACH, p.x, cells.x - 1u, picture_inset.xz * (float)cells.x);
    EquationOut[p] = e;
}

// The way between two coarse cells: half of the inner link, the link between them, half of the
// other inner link; what all of it wants adds up. A cell beyond an odd edge has no inner way.
float LinkRight(int2 p) {
    if (p.x + 1 >= (int)size.x) return 1.0e6f;
    return Equation[p].x;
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
    [unroll] for (int r = 0; r < 2; ++r) {
        int2 row = p + int2(0, r);
        float4 a = Equation[row], b = Equation[row + int2(1, 0)], c = Equation[row + int2(2, 0)];
        if (has_right && row.y < end.y) {
            float way = 1.0f / (0.5f / (LinkRight(row) + e) + 1.0f / (LinkRight(row + int2(1, 0)) + e) + 0.5f / (LinkRight(row + int2(2, 0)) + e));
            link += way;
            pull += way * (0.5f * a.z + b.z + 0.5f * c.z);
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
    EquationOut[id.xy] = float4(link, below, wanted, tie);
    if (id.x == 0u) {
        // The outermost coarse cell stands in the middle of two: half a step inside the side.
        int first = p.y, second = min(p.y + 1, end.y - 1);
        Output[uint2(0u, id.y)] = 0.5f * (Sides[int2(0, first)] + Sides[int2(0, second)]) + 0.25f * (inner.x + inner.y);
        Output[uint2(1u, id.y)] = 0.5f * (Sides[int2(1, first)] + Sides[int2(1, second)]) - 0.25f * (outer.x + outer.y);
    }
}

// --- what holds ----------------------------------------------------------------------------------

// Only negative steps can release. Blend towards zero residual as the
// requested closure grows from zero to a full outline on this grid.
float2 InUse(float4 e, float current_step) {
    float release = DepthFieldStep(0.0f, OUTLINE_FROM, -e.z);
    float target = e.z - release * max(e.z - current_step, 0.0f);
    return e.x * float2(1.0f, target);
}

// Links to the right and left as used, the grid's own link down, the ties, and the right side.
void WriteSystem(int2 p, float2 right, float2 left, float2 left_side, float2 right_side) {
    float4 here = Equation[p];
    float tie = here.w;
    float wish = left.y - right.y;
    // Both cross derivatives use the same correction. stride is the spacing of
    // this grid in depth cells. Coarse initialization has no shear correction.
    if (stride > 0.0f) {
        float2 extent = 4.0f * (float2)((cells + 3u) / 4u);
        float2 edge = float2(p.x + 0.5f, p.y) * stride / extent;
        float cross0 = Reference.SampleLevel(Linear, edge, 0.0f).z;
        float cross1 = Reference.SampleLevel(Linear, edge + float2(0, stride / extent.y), 0.0f).z;
        wish -= stride * (here.y * cross1 - Equation[p - int2(0,1)].y * cross0);
    }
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
    return (mode & FROM_VALUES) != 0u ? Answer[p] : FromCoarser(p);
}

[numthreads(8, 8, 1)]
void system_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 p = (int2)id.xy;
    int2 before = p - int2(1, 0), after = p + int2(1, 0);
    float4 here = Equation[p], left = Equation[before];
    float first = Sides[int2(0, p.y)], last = Sides[int2(1, p.y)], x = 0.0f;
    float2 steps = float2(here.z, left.z);
    float2 sides = 1.0f;
    [branch] if (mode != FROM_NOTHING) {
        x = Value(p);
        sides = saturate(1.0f + float2(x - first, last - x) / SLACK);
        [branch] if (mode != ON_FINER) steps = float2(Value(after) - x, x - Value(before));
    }
    WriteSystem(p, InUse(here, steps.x), InUse(left, steps.y), float2(sides.x, first), float2(sides.y, last));
    X[p] = x;
}
