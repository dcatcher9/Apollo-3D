// Shared placement. A surface resists change of scale and shear.
// At an outline balance the remaining opening and the relative translation:
// (g-x)^2/2 + x^2/2 with x = m_left - m_right. No imposed growth.
// Preserve Q's coverage measurement, support budget and placement springs.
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
static const uint FROM_NOTHING = 0u;
static const uint FROM_VALUES = 1u;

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
    float exposure = 1.0f;
    int owner = -1;
    // Test the exposed end at i against *every* layer that can reach it.
    // d is the distance of a projected centre from this projected centre.
    [loop] for (int k=start; k<=stop; ++k) {
        int j = i + k*dir;
        float v = peaks[j].x;
        float d = k + (v - s);
        if (d > 0.0f) {
            if (d <= 1.0f) return;
            // The equation weights the owning crossing once. Every other
            // crossing can close the same opening, even on another layer.
            if (owner >= 0 && (k-1) + (prior-s) <= 0.0f) {
                exposure = min(exposure, DepthFieldStep(OUTLINE_FROM, OUTLINE_TO, abs(v - prior)));
                if (exposure <= 0.0f) return;
            }
            if (owner < 0) owner = j;
            nearest = min(nearest, d);
        } else if (k>0 && d == 0.0f) return;
        if (k - radius > nearest) break;
        prior = v;
    }
    if (owner >= 0) {
        int edge = owner - (dir>0 ? 1 : 0);
        if (edge >= 0 && edge+1<n) InterlockedAdd(asked[edge], (uint)round(exposure*(nearest-1.0f)*65536.0f));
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
        float surface = SurfaceBond(jump);
        float gap = min(jump, Gaps[p]);
        float stiffness = 0.5f * (firm + Firmness(DepthFieldNearness(right, far_shift), top));
        float a = surface * stiffness;
        float o = 1.0f - surface;
        e.x = 2.0f * (a + o);
        e.z = (a * HorizontalTarget(p) - 0.5f * o * gap) / (a + o);
    }
    if (has_down) {
        float jump = abs(below - here) * (float)cells.x;
        float link = 0.5f * (firm + Firmness(DepthFieldNearness(below, far_shift), top));
        e.y = 2.0f * SurfaceBond(jump) * link;
    }
    e.w = 2.0f * PlacementTie(firm, PLACEMENT_REACH, p.x, cells.x - 1u, picture_inset.xz * (float)cells.x);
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
    }
    float wanted = pull / max(link, 1.0e-12f);
    EquationOut[id.xy] = float4(link, below, wanted, tie);
}

// A signed slope may be compression on a surface. No sign-based release.
void WriteSystem(int2 p, float2 right, float2 left) {
    float4 here = Equation[p];
    float tie = here.w;
    float wish = left.y - right.y;
    // The third component targets m_y. stride is the spacing of
    // this grid in depth cells. Coarse initialization has no shear correction.
    if (stride > 0.0f) {
        float2 extent = 4.0f * (float2)((cells + 3u) / 4u);
        float2 edge = float2(p.x + 0.5f, p.y) * stride / extent;
        float cross0 = Reference.SampleLevel(Linear, edge, 0.0f).z;
        float cross1 = Reference.SampleLevel(Linear, edge + float2(0, stride / extent.y), 0.0f).z;
        wish -= stride * (here.y * cross1 - Equation[p - int2(0,1)].y * cross0);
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
    float4 r = Equation[p], l = Equation[p - int2(1,0)];
    WriteSystem(p, r.x * float2(1.0f,r.z), l.x * float2(1.0f,l.z));
    X[p] = mode == FROM_NOTHING ? 0.0f : Value(p);
}
