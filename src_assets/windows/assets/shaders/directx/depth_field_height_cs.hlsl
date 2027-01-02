// Coupled displacement u=(m,n), driven only by missing coverage.
// Surface energy: f/2 * (|grad u|^2 + (m_x-n_y)^2 + (m_y+n_x)^2).
// The conditional target gradients are (n_y,-n_x)/2 and (-m_y,m_x)/2.
#include "include/depth_field_warp.hlsl"

Texture2D<float2> Pooled : register(t3);
Texture2D<float> Growth : register(t4);                     // n
Texture2D<float> Across : register(t5);                    // m
Texture2D<float4> Target : register(t6);                   // m_x, n_y, m_y, n_x

RWTexture2D<float2> PooledOut : register(u0);
RWTexture2D<float4> LinksOut : register(u1);
RWTexture2D<float> Output : register(u2);
RWTexture2D<float4> NextTarget : register(u3);

static const float REACH = PLACEMENT_REACH / 4.0f;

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
                sum += float2(w, s * (float)cells.x);
                count += 1.0f;
            }
        }
    }
    PooledOut[id.xy] = sum / max(count, 1.0f);
    // Zero derivative targets give an identically zero vertical solution.
    Output[id.xy] = 0.0f;
    NextTarget[id.xy] = 0.0f;
}

// One coarse step spans four cells. Exclude disparity breaks from the
// surface gradient so a closure across layers is not a local scale.
float Bond(float2 p, float2 q) {
    return SurfaceBond((p.y - q.y) * 0.25f);
}

float Weight(float2 p, float2 q) {
    // The height V-cycle interpolates across every link. Keep the positive
    // placement weights there. Only Tangent transfers surface derivatives.
    return 0.5f * (p.x + q.x);
}

[numthreads(8, 8, 1)]
void links_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 p = (int2)id.xy;
    bool has_right = p.x + 1 < (int)size.x, has_down = p.y + 1 < (int)size.y;
    float2 here = Pooled[p], left = Pooled[p - int2(1, 0)], above = Pooled[p - int2(0, 1)];
    float2 right = Pooled[p + int2(1, 0)], below = Pooled[p + int2(0, 1)];
    float4 k;
    k.x = has_right ? Weight(here, right) : 0.0f;
    k.y = has_down ? Weight(here, below) : 0.0f;
    k.z = PlacementTie(here.x, REACH, p.y, size.y - 1u, picture_inset.yw * (cells.y * 0.25f));
    float back = p.x > 0 ? Weight(here, left) : 0.0f;
    float up = p.y > 0 ? Weight(here, above) : 0.0f;
    k.w = 1.0f / max(k.x + k.y + k.z + back + up, 1.0e-12f);
    LinksOut[p] = k;
    // Average derivative targets at the endpoints of each four-cell link.
    float4 center = Target[p];
    Output[p] = 2.0f * (back * (center.w + Target[p - int2(1,0)].w)
                      - k.x * (center.w + Target[p + int2(1,0)].w)
                      + up * (center.y + Target[p - int2(0,1)].y)
                      - k.y * (center.y + Target[p + int2(0,1)].y));
}

float2 Movement(int2 p) {
    return float2(Across[p], Growth[p]);
}

float2 Tangent(int2 p, int2 dir) {
    int2 lo = max(p-dir, int2(0,0));
    int2 hi = min(p+dir, (int2)size-1);
    float2 a = Movement(p);
    float2 left = Bond(Pooled[lo], Pooled[p]) * (a - Movement(lo));
    float2 right = Bond(Pooled[p], Pooled[hi]) * (Movement(hi) - a);
    return (left + right) * 0.25f / max(1.0f, (float)dot(hi-lo, dir));
}

float4 Correct(int2 p) {
    float2 dx = Tangent(p, int2(1,0));
    float2 dy = Tangent(p, int2(0,1));
    return 0.5f * float4(dy.y, dx.x, -dx.y, -dy.x);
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
    if (mode == 1u) {
        NextTarget[id.xy] = Correct(int2(id.xy));
        return;
    }
    float row = 4.0f * (float)id.y + 1.5f;
    float shown = ShownRow(int2(id.xy), row);
    Output[id.xy] = (clamp(shown, 0.0f, (float)cells.y - 1.0f) - clamp(row, 0.0f, (float)cells.y - 1.0f)) / (float)cells.y;
}
