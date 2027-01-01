// Coupled placement on a four-cell grid. For a displacement (m,n), the
// Jacobian splits into a uniform scale and rotation plus [a,b; b,-a],
// where 2a = m_x - n_y and 2b = m_y + n_x. Feed only the latter back
// to both global solves. All iterations belong to this picture.
#include "include/depth_field_warp.hlsl"

Texture2D<float2> Pooled : register(t3);
Texture2D<float> Growth : register(t4);                     // n
Texture2D<float> Across : register(t5);                    // m
Texture2D<float4> Target : register(t6);                   // xx, yy, xy = yx, initial xx

RWTexture2D<float2> PooledOut : register(u0);
RWTexture2D<float4> LinksOut : register(u1);
RWTexture2D<float> Output : register(u2);
RWTexture2D<float4> NextTarget : register(u3);

static const float REACH = GROWTH_REACH / 4.0f;

[numthreads(8, 8, 1)]
void pool_main(uint3 id : SV_DispatchThreadID) {
    int2 begin = 4 * (int2)id.xy;
    if (any(begin >= (int2)cells)) return;
    int2 end = min(begin + 4, (int2)cells);
    float far_shift = DepthFieldFarShift(State[0].page);
    float top = FirmnessTop();
    float2 sum = 0.0f;
    float count = 0.0f;
    [unroll] for (int j = 0; j < 4; ++j) {
        [unroll] for (int i = 0; i < 4; ++i) {
            int2 p = begin + int2(i,j);
            if (all(p < end)) {
                float s = Widened(p);
                float w = Firmness(DepthFieldNearness(s, far_shift), top);
                sum += float2(w, w * Larger(s, far_shift));
                count += 1.0f;
            }
        }
    }
    float2 cellsum = sum / max(count, 1.0f);
    // Estimate one-eye parallax exposed beside this surface in units of
    // the existing growth reach. A nearer neighbour cannot open this edge.
    float cap = cellsum.y / max(cellsum.x, 1.0e-6f);
    float here = far_shift + cap / GROWTH;
    const int samples = 32;
    float2 opened = 0.0f;
    [loop] for (int k = 0; k < samples; ++k) {
        int dx = (int)round((k + 0.5f) * (GROWTH_REACH / samples));
        int2 c = begin + int2(1,1);
        float2 other = float2(Widened(c - int2(dx,0)), Widened(c + int2(dx,0)));
        float2 width = (float)cells.x * max(0.0f, here - other);
        opened = max(opened, width);
    }
    float predicted = max(opened.x, opened.y) / GROWTH_REACH;
    float g = min(cap, predicted);
    PooledOut[id.xy] = float2(cellsum.x, g);
    NextTarget[id.xy] = float4(g, g, 0.0f, g);
}

[numthreads(8, 8, 1)]
void links_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 p = (int2)id.xy;
    bool has_right = p.x + 1 < (int)size.x, has_down = p.y + 1 < (int)size.y;
    float2 here = Pooled[p], left = Pooled[p - int2(1, 0)], above = Pooled[p - int2(0, 1)];
    float2 right = Pooled[p + int2(1, 0)], below = Pooled[p + int2(0, 1)];
    float4 k;
    k.x = has_right ? 0.5f * (here.x + right.x) : 0.0f;
    k.y = has_down ? 0.5f * (here.x + below.x) : 0.0f;
    k.z = PlacementTie(here.x, REACH, p.y, size.y - 1u, picture_inset.yw * (cells.y * 0.25f));
    float back = p.x > 0 ? 0.5f * (here.x + left.x) : 0.0f;
    float up = p.y > 0 ? 0.5f * (here.x + above.x) : 0.0f;
    k.w = 1.0f / max(k.x + k.y + k.z + back + up, 1.0e-12f);
    LinksOut[p] = k;
    // Average derivative targets at the endpoints of each four-cell link.
    float4 center = Target[p];
    Output[p] = 2.0f * (back * (center.z + Target[p - int2(1,0)].z)
                      - k.x * (center.z + Target[p + int2(1,0)].z)
                      + up * (center.y + Target[p - int2(0,1)].y)
                      - k.y * (center.y + Target[p + int2(0,1)].y));
}

// An anchored surface expands faster at its free ends. Matching that local
// derivative alone pinches its sides. Measure the scale over the placement
// reach, fading back to the local slope when firmness changes along the way.
float VerticalScale(int2 p, float local) {
    int lo = max(p.y - (int)REACH, 0);
    int hi = min(p.y + (int)REACH, (int)size.y - 1);
    float rise = Growth[int2(p.x, hi)] - Growth[int2(p.x, lo)];
    float along = rise / max(4.0f * (hi - lo), 1.0f);
    float firm = Pooled[p].x;
    float2 support = 1.0f;
    [unroll] for (int s = 1; s <= 4; ++s) {
        int2 q = p.y + (int2(lo - p.y, hi - p.y) * s) / 4;
        float2 f = float2(Pooled[int2(p.x, q.x)].x, Pooled[int2(p.x, q.y)].x);
        support *= min(f, firm) / max(f, firm);
    }
    return lerp(local, along, support.x * support.y);
}

float2 Movement(int2 p) {
    return float2(Across[p], Growth[p]);
}

// Measure the conformal residual in both axes on the same iterate.
float4 Correct(int2 p) {
    const int2 directions[4] = {int2(1,0), int2(0,1), int2(-1,0), int2(0,-1)};
    float2 here = Pooled[p];
    float2 uv = Movement(p);
    float2 dx = 0.0f, dy = 0.0f;
    float2 mass = 0.0f;
    [unroll] for (int i = 0; i < 4; ++i) {
        int2 dir = directions[i];
        int2 q = p + dir;
        if (all(q >= 0) && all(q < (int2)size)) {
            float w = min(here.x, Pooled[q].x);
            float2 du = (Movement(q) - uv) * 0.25f;
            // Cauchy weights reduce the influence of disocclusion jumps.
            w *= rcp(1.0f + dot(du,du) / max(here.y * here.y, 1.0e-12f));
            dx += w * dir.x * du;
            dy += w * dir.y * du;
            mass += w * abs(dir);
        }
    }
    dx /= max(mass.x, 1.0e-12f);
    dy /= max(mass.y, 1.0e-12f);
    float2 error = 0.5f * float2(dx.x - VerticalScale(p, dy.y), dx.y + dy.x);
    float4 prior = Target[p];
    // A bounded dual update: opposite corrections preserve the sum of
    // the two scale targets. Do not turn a surface link into a gap link.
    float2 stress = float2(prior.w - prior.x, -prior.z) + error;
    stress *= here.y * rsqrt(dot(stress,stress) + here.y * here.y + 1.0e-12f);
    stress.x = min(prior.w, stress.x);
    return float4(prior.w - stress.x, here.y + stress.x, -stress.y, prior.w);
}

// Invert the piecewise-linear row map at its own knots. The two virtual
// end segments continue the displacement with constant boundary values.
// This avoids fixed-point lag on steep but monotone mappings.
float ShownRow(int2 p, float row) {
    int lo = -1, hi = (int)size.y;
    [loop] while (hi - lo > 1) {
        int mid = (lo + hi) >> 1;
        float y = 4.0f * mid + 1.5f + Growth[int2(p.x,mid)];
        if (y < row) lo = mid;
        else hi = mid;
    }
    float n0 = Growth[int2(p.x, max(lo,0))];
    float n1 = Growth[int2(p.x, min(hi,(int)size.y - 1))];
    float f = saturate((row - (4.0f * lo + 1.5f + n0)) / max(4.0f + n1 - n0, 1.0e-6f));
    return row - lerp(n0, n1, f);
}

[numthreads(8, 8, 1)]
void rows_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    // First estimate x expansion from the initial y solve. Subsequent
    // passes correct both components and finally publish inverse rows.
    if (mode == 2u) {
        int2 p = (int2)id.xy;
        int lo = max(p.y - 1, 0), hi = min(p.y + 1, (int)size.y - 1);
        float rise = Growth[int2(p.x,hi)] - Growth[int2(p.x,lo)];
        float g = Pooled[p].y;
        float start = clamp(VerticalScale(p, rise / max(4.0f * (hi - lo), 1.0f)), 0.0f, g);
        NextTarget[p] = float4(start, g, 0.0f, start);
        return;
    }
    if (mode == 1u) {
        NextTarget[id.xy] = Correct(int2(id.xy));
        return;
    }
    float row = 4.0f * (float)id.y + 1.5f;
    float shown = ShownRow(int2(id.xy), row);
    Output[id.xy] = (clamp(shown, 0.0f, (float)cells.y - 1.0f) - clamp(row, 0.0f, (float)cells.y - 1.0f)) / (float)cells.y;
}
