// From the calmed depth to one shift per cell.
//
//   t = (depth - far end) / scale            one fixed camera: the scene keeps its scale
//   y = t - 0.32 sin(2 pi t) / (2 pi)        the middle of the scene gets a third more depth
//   y + r c                                  c: weak shapes inside surfaces made stronger,
//                                            r: the more the shallower the setting
//
// c is the solution of one equation over the whole picture (depth_field_solve_cs.hlsl):
// slopes inside a surface are to grow by a gain that is large for weak and small for strong ones,
// outlines hold c at zero on both sides, so rims and background stay where the curve puts them.
// Measure which directions actually bend. A constant slope can describe a flat sheet
// at any angle. It need not grow, or weaken a curve that runs across it.
// Relief uses 2x2 means. The tilt fit below keeps every horizontal depth sample.
//
//   slopes_main   steps to the next place, right and down, and how far each stays on one surface
//   blur_main     those steps, mean over a neighbourhood inside the surface (mode 0 rows, 1 columns)
//   rims_main     outlines and changes of slope on every fourth cell
//   spread_main   outlines made wide and soft, mean change of slope (mode 0, 1 widen; 2, 3 soften)
//   wish_main     the equation: links, how firmly each place is held at zero, and its right side
//   depth_main    measure the affine component in rows, average the correction
//                 vertically within the surface, then apply it to the layout.
#include "include/depth_field.hlsl"

Texture2D<float> Kept : register(t0);
StructuredBuffer<DepthFieldState> State : register(t1);
Texture2D<float4> Slopes : register(t2);                    // step right x share, share, step down x share, share
Texture2D<float4> Smooth : register(t3);
Texture2D<float4> Rims : register(t4);                      // outline, mean squared curvature matrix xx, yy, xy
Texture2D<float> Shapes : register(t5);
Texture2D<float4> TrendIn : register(t6);                  // signed layout correction and depth
SamplerState Linear : register(s0);

RWTexture2D<float4> SlopesOut : register(u0);               // slopes, rims, links or trend
RWTexture2D<float> Output : register(u1);

static const float WEAKEST_GAIN = 12.0f;                    // gain at vanishing curvature slope
static const float SLOPE = 0.016f;                          // from one place to the next, two cells on
// Peak of S log(1 + G s / S) - s. Use it as the limit of a monotone
// correction, so a steeper part of a surface never asks for less relief.
static const float EXTRA_LIMIT = SLOPE * (log(WEAKEST_GAIN) - 1.0f + 1.0f / WEAKEST_GAIN);
static const float REACH = 20.0f;                           // on steep slopes, in places
static const float FULL_TIE_SLOPE = 0.25f * SLOPE;         // gentler slopes share relief over a wider area
static const float RIM_SHARE = 0.2f;                        // right beside an outline only this much is added
static const float STRONG_SHAPE = 0.125f;                   // see Slower()
static const float NEAR_SURFACE = 0.3f;                     // the same for a surface beyond the near end
static const float NEAR_SHAPE = 0.4f;                       // and for the shapes on it

// Goes on without an end, only ever more slowly: at `half_way` half as fast as at first.
float Slower(float value, float half_way) {
    return half_way * log(1.0f + value / half_way);
}

float Depth(int2 place) {
    place = clamp(place, 0, (int2)size - 1);
    return Kept.SampleLevel(Linear, (2.0f * (float2)place + 1.0f) / (float2)cells, 0.0f) / State[0].scale;
}

// An outline: the depth changes over eight cells by more than a slope inside a surface can.
float Jump(int2 place, int2 along) {
    return DepthFieldStep(0.06f, 0.16f, abs(Depth(place + 2 * along) - Depth(place - 2 * along)));
}

float2 Step(int2 place, int2 along) {
    // The last one has no neighbour beyond it and repeats the last step.
    place = min(place, (int2)size - 1 - along);
    float share = 1.0f - max(Jump(place, along), Jump(place + along, along));
    return float2((Depth(place + along) - Depth(place)) * share, share);
}

[numthreads(8, 8, 1)]
void slopes_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    SlopesOut[id.xy] = float4(Step((int2)id.xy, int2(1, 0)), Step((int2)id.xy, int2(0, 1)));
}

// Two eleven-place means give a triangle with nonnegative frequency response.
// Pair adjacent weights in each bilinear tap to cover all 21 places without gaps.
static const float2 TAPS[6] = {
    float2(0.0f,          11.0f / 121.0f),
    float2(28.0f / 19.0f, 19.0f / 121.0f),
    float2(52.0f / 15.0f, 15.0f / 121.0f),
    float2(60.0f / 11.0f, 11.0f / 121.0f),
    float2(52.0f / 7.0f,   7.0f / 121.0f),
    float2(28.0f / 3.0f,   3.0f / 121.0f)
};

float4 SmoothLine(Texture2D<float4> from, uint2 place, float2 axis, bool slopes) {
    float2 middle = ((float2)place + 0.5f) / (float2)size;
    float2 along = axis / (float2)size;
    float2 reach = 1.0f;
    float weight = TAPS[0].y;
    float4 sum = from.SampleLevel(Linear, middle, 0.0f) * TAPS[0].y;
    [unroll] for (uint i = 1u; i < 6u; ++i) {
        float2 offset = along * TAPS[i].x;
        float4 a = from.SampleLevel(Linear, middle + offset, 0.0f);
        float4 b = from.SampleLevel(Linear, middle - offset, 0.0f);
        // A valid slope beyond a break belongs to the other surface. Carry
        // the intervening shares independently on each side of the centre.
        if (slopes) reach *= float2(dot(a.yw, axis), dot(b.yw, axis));
        sum += (reach.x * a + reach.y * b) * TAPS[i].y;
        weight += (reach.x + reach.y) * TAPS[i].y;
    }
    return slopes ? sum / weight : sum;
}

[numthreads(8, 8, 1)]
void blur_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    SlopesOut[id.xy] = SmoothLine(Slopes, id.xy, mode == 0u ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f), true);
}

// Estimate the three entries of the symmetric second derivative H from
// adjacent steps. A step already includes its share. Multiply by the other
// share too, so a difference across an outline contributes nothing.
float4 Surface(int2 place) {
    float4 here = Slopes[place];
    float4 left = Slopes[int2(max(place.x - 1, 0), place.y)];
    float4 above = Slopes[int2(place.x, max(place.y - 1, 0))];
    float2 previousStep = float2(left.x, above.z);
    float2 previousShare = float2(left.y, above.w);
    float rim = 1.0f - min(min(here.y, previousShare.x), min(here.w, previousShare.y));
    float2 diff = (here.xz * previousShare - previousStep * here.yw) / SLOPE;
    float mixed = 0.5f * (here.z * left.w - left.z * here.w + here.x * above.y - above.x * here.y) / SLOPE;
    mixed *= previousShare.x * previousShare.y;
    // Compare slope changes over half the reach of the solve. A sudden
    // break carries little evidence of curvature on either side. Accumulate
    // H^T H so convex and concave parts contribute equally in each direction.
    float3 h = float3(diff, mixed) * (0.5f * REACH);
    float3 value = h * exp(-4.0f * (dot(h, h) + h.z * h.z));
    float2 squares = value.xy * value.xy + value.z * value.z;
    return float4(rim, squares, (value.x + value.y) * value.z);
}

float Rim(int2 place) {
    return Surface(place).x;
}

[numthreads(8, 8, 1)]
void rims_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= coarse)) return;
    float4 sum = 0.0f;
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        int2 place = min(2 * (int2)id.xy + int2(i & 1u, i >> 1u), (int2)size - 1);
        sum += 0.25f * Surface(place);
    }
    SlopesOut[id.xy] = sum;
}

[numthreads(8, 8, 1)]
void spread_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 along = (mode & 1u) == 0u ? int2(1, 0) : int2(0, 1);
    if (mode >= 2u) {
        SlopesOut[id.xy] = SmoothLine(Rims, id.xy, (float2)along, false);
        return;
    }
    float most = 0.0f;
    float3 around = 0.0f;
    [unroll] for (int k = -5; k <= 5; ++k) {
        float4 here = Rims[clamp((int2)id.xy + k * along, 0, (int2)size - 1)];
        most = max(most, here.x);
        around += here.yzw;
    }
    SlopesOut[id.xy] = float4(most, around / 11.0f);
}

float4 Around(int2 place) {
    return Rims.SampleLevel(Linear, ((float2)place + 0.5f) / (2.0f * (float2)coarse), 0.0f);
}

float RimShare(float4 rims) {
    return RIM_SHARE + (1.0f - RIM_SHARE) * (1.0f - saturate(rims.x));
}

float2 Slope(int2 place) {
    float4 smooth = Smooth[place];
    return smooth.xz / max(smooth.yw, 0.02f);
}

// For the local mean Q of H^T H, use Q (Q + r I)^-1 times the gradient.
// A direction with curvature energy e keeps the fraction e / (e + r).
// On a plane both are zero. Across a curved surface the straight component
// drops out of the gain and the tie as well as the requested extra slope.
float2 Curved(float2 gradient, float3 h) {
    float2 diagonal = h.xy;
    float other = h.z;
    float2 projected = diagonal * gradient + other * gradient.yx;
    // The regularizer uses the local slope and one quarter of the total
    // bending energy. Keep it nonzero even on a completely flat patch.
    float a = (1.0f / 16.0f) * max(length(gradient) / SLOPE, 1.0f / REACH);
    float spread = h.x + h.y;
    float r = a * a + spread * 0.25f;
    // Half precision may have rounded a rank-one matrix just below zero.
    float det = max(h.x * h.y - h.z * h.z, 0.0f);
    return (det * gradient + r * projected) / max(det + r * (diagonal.x + diagonal.y + r), 1.0e-17f);
}

// What the step from this place to the next one, to the right or down, still lacks. At the
// picture's sides the step goes on, so a plain floor, wall or meadow asks for nothing at all.
float Lack(int2 place, bool down) {
    int2 along = down ? int2(0, 1) : int2(1, 0);
    place = clamp(place, 0, (int2)size - 1 - along);
    int2 next = place + along;
    float2 here = Slope(place), beside = Slope(next);
    // Centre both components on the link connecting these two samples.
    float2 link = down ? float2(0.5f * (here.x + beside.x), here.y) : float2(here.x, 0.5f * (here.y + beside.y));
    float4 rims = Around(place);
    float2 curve = Curved(link, rims.yzw);
    float step = down ? curve.y : curve.x;
    float slope = length(curve);
    float extra = (WEAKEST_GAIN - 1.0f) / (1.0f + (WEAKEST_GAIN - 1.0f) * slope / EXTRA_LIMIT);
    float share = min(RimShare(rims), RimShare(Around(next)));
    return extra * step * share * (down ? Slopes[place].w : Slopes[place].y);
}

[numthreads(8, 8, 1)]
void wish_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 place = (int2)id.xy;
    float2 on = id.xy + 1u < size ? 1.0f : 0.0f, back = id.xy > 0u ? 1.0f : 0.0f;
    // A fixed tie can pull the middle of a broad, shallow crown below its steeper sides.
    // Let the correction reach across gentle slopes. Keep a small tie even on a plane
    // to anchor the solve, and keep the full outline constraint at every slope.
    float2 slope = Curved(Slope(place), Around(place).yzw);
    float strength = saturate(0.01f + dot(slope, slope) / (FULL_TIE_SLOPE * FULL_TIE_SLOPE));
    float tie = 4.0f * Rim(place) + strength / (REACH * REACH);
    SlopesOut[place] = float4(on, tie, 1.0f / (on.x + on.y + back.x + back.y + tie));
    Output[place] = Lack(place - int2(1, 0), false) - Lack(place, false) + Lack(place - int2(0, 1), true) - Lack(place, true);
}

// An affine fit can retain its full tilt only where the support resolves it.
// Measure spatial support against the same triangular kernel as ScaleX.
static const float SHIFT_SLOPE = 0.04f;
static const float OUTLINE_FROM = 0.03f;
static const float OUTLINE_TO = 0.07f;

// Each scan covers ten entries. 208 summaries and two 2080-float lines
// occupy 31,616 bytes of group memory. All 256 lanes reach every barrier.
#define LINE_LIMIT 2080
#define SCANS 208
#define LINE_THREADS 256
#define EACH(i, count) [loop] for (uint i = thread; i < count; i += LINE_THREADS)
groupshared float line_depth[LINE_LIMIT];

groupshared uint2 line_carried[2][4 * SCANS];

float Outline(float change) {
    return DepthFieldStep(OUTLINE_FROM, OUTLINE_TO, change);
}

float Layout(float t, float shape) {
    float u = saturate(t);
    float y = u - 0.32f / 6.2831853f * sin(6.2831853f * u) + 0.68f * (t - u);
    shape = sign(shape) * Slower(abs(shape), STRONG_SHAPE);
    shape *= DepthFieldStep(0.0f, 0.3f, saturate(y));
    // Compose the two terms directly, in percent per unit of strength.
    float2 rate = SceneRates(in_front + behind);
    if (y > 1.0f) y = 1.0f + Slower(y - 1.0f, NEAR_SURFACE);
    float surface = rate.x * max(1.0f, y);
    y = dot(rate, float2(y, shape));
    if (y > surface) y = surface + Slower(y - surface, rate.x * NEAR_SHAPE);
    return y;
}

// Fit depth z and layout d against x. Weight a sample by the product of edge
// weights on the way to it. A depth break in either direction stops the fit.
// centre holds the weighted means (x, z, d) and weight. sum holds the
// unnormalised central moments xx, zz, xz and xd. through is the weight
// passed to the next segment in the direction of the scan.
struct Fit {
    float4 centre;
    float4 sum;
    float through;
};

Fit EmptyFit(bool integrate) {
    Fit fit;
    fit.centre = fit.sum = 0.0f;
    fit.through = 1.0f;
    if (integrate) fit.centre.w = 1.0f;
    return fit;
}

Fit Join(bool integrate, Fit a, Fit b) {
    if (integrate) {
        // centre = (weight, weighted offset, offset to next segment, transmission).
        // The start of b is displaced by a.z from the start of a.
        a.centre.xy += a.centre.w * float2(b.centre.x, b.centre.y + a.centre.z * b.centre.x);
        a.centre.z += b.centre.z;
        a.centre.w *= b.centre.w;
        return a;
    }
    // Parallel weighted variance and covariance update. Keeping the sums
    // centred avoids subtracting two large x^2 terms near the right edge.
    float more = a.through * b.centre.w;
    float part = more / max(a.centre.w + more, 1.0e-20f);
    float3 delta = b.centre.xyz - a.centre.xyz;
    a.sum += a.through * b.sum + delta.xyxx * delta.xyyz * (a.centre.w * part);
    a.centre.xyz += part * delta;
    a.centre.w += more;
    a.through *= b.through;
    return a;
}

groupshared float throughTo[2][SCANS];
// Layout becomes the slope and then the correction in place.
groupshared float trend[LINE_LIMIT];

// Use the same associative scan for the fit, its integral and a column mean.
// The column scan accumulates the signed offsets themselves with zero step.
// This keeps the correction continuous when a gap opens at the end of a row.
static const uint FIT_ROW = 0u;
static const uint INTEGRATE_ROW = 1u;
static const uint AVERAGE_COLUMN = 2u;

Fit PointFit(uint operation, int x, int step, int count) {
    bool integrate = operation != FIT_ROW;
    Fit a = EmptyFit(integrate);
    if (x < count) {
        int next = clamp(x + step, 0, count - 1);
        float change = abs(line_depth[x] - line_depth[next]);
        float across = 1.0f - Outline(change);
        if (operation == AVERAGE_COLUMN) {
            float decay = 1.0f / ((float)(1u + 2u * ((3u * cells.x) / 200u)));
            float carry = (x < count / 2) == (next < count / 2) ? across * exp(-decay - change / OUTLINE_FROM) : 0.0f;
            a.centre = float4(1.0f, trend[x], 0.0f, carry);
            return a;
        }
        a.centre = float4((float)x, line_depth[x], trend[x], 1.0f);
        a.through = across * exp(-change / NEAR_SURFACE);
        // Integrate the fitted tilt as a signed affine correction. It can move
        // the crown of a biased curve without damping its second derivative.
        if (integrate) {
            float offset = (float)step * 0.5f * (trend[x] + trend[next]);
            a.centre = float4(1.0f, 0.0f, offset, a.through);
        }
    }
    return a;
}

// Each thread owns four words in each bank.
void PutFit(bool integrate, uint bank, uint i, Fit a) {
    line_carried[bank][4u * i] = asuint(a.centre.xy);
    line_carried[bank][4u * i + 1u] = asuint(a.centre.zw);
    if (integrate) return;
    line_carried[bank][4u * i + 2u] = asuint(a.sum.xy);
    line_carried[bank][4u * i + 3u] = asuint(a.sum.zw);
    throughTo[bank][i] = a.through;
}

Fit GetFit(bool integrate, uint bank, uint i) {
    Fit a = EmptyFit(integrate);
    a.centre = asfloat(uint4(line_carried[bank][4u * i], line_carried[bank][4u * i + 1u]));
    if (integrate) return a;
    a.sum = asfloat(uint4(line_carried[bank][4u * i + 2u], line_carried[bank][4u * i + 3u]));
    a.through = throughTo[bank][i];
    return a;
}

float TiltChange(Fit fit, float unit) {
    // A fitted tilt changes the width difference, while its affine part
    // contributes no curvature. Keep the fraction of explained variance
    // supported within the second moment of the reconstruction basis.
    float xx = max(fit.sum.x, 1.0e-12f);
    float explained = saturate(fit.sum.z * fit.sum.z / max(xx * fit.sum.y, 1.0e-20f));
    float b = (float)(1u + 2u * ((3u * cells.x) / 200u));
    // A triangular kernel has variance (b^2-1)/6, in full cells.
    float support = saturate(6.0f * xx / max((b*b - 1.0f) * fit.centre.w, 1.0e-12f));
    float residual = 1.0f - explained * support;
    float slope = fit.sum.w / xx;
    float ratio = slope * unit / SHIFT_SLOPE;
    // Match the weak-tilt correction to third order. For a fixed fit quality,
    // d(s / sqrt(1 + 2 r s^2)) / ds = (1 + 2 r s^2)^(-3/2) stays positive.
    float keep = rsqrt(1.0f + 2.0f * residual * ratio * ratio);
    return slope * (1.0f - keep);
}

// Each call uses a constant operation. Only the first one needs the moments.
void ScanLine(uint thread, int count, float unit, uint operation) {
    bool integrate = operation != FIT_ROW;
    // Summarise each block in both directions. Scan the block summaries,
    // then combine them with the two partial fits inside each block.
    const int per = LINE_LIMIT / SCANS;
    int start = (int)thread * per;
    Fit left = EmptyFit(integrate), right = EmptyFit(integrate);
    [loop] for (int i = 0; i < per; ++i) {
        left = Join(integrate, PointFit(operation, start + i, -1, count), left);
        right = Join(integrate, PointFit(operation, start + per - 1 - i, 1, count), right);
    }
    [loop] for (uint hop = 1u; hop <= LINE_THREADS; hop *= 2u) {
        if (thread < SCANS) {
            PutFit(integrate, 0u, thread, left);
            PutFit(integrate, 1u, thread, right);
        }
        GroupMemoryBarrierWithGroupSync();
        if (hop < LINE_THREADS) {
            if (thread >= hop && thread < SCANS) left = Join(integrate, left, GetFit(integrate, 0u, thread - hop));
            if (thread + hop < SCANS) right = Join(integrate, right, GetFit(integrate, 1u, thread + hop));
        } else {
            left = EmptyFit(integrate);
            right = EmptyFit(integrate);
            if (thread > 0u && thread < SCANS) left = GetFit(integrate, 0u, thread - 1u);
            if (thread + 1u < SCANS) right = GetFit(integrate, 1u, thread + 1u);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    Fit beyond[per];
    [unroll] for (int k = per - 1; k >= 0; --k) {
        Fit one = PointFit(operation, start + k, 1, count);
        // Exclude the centre from the right fit. For the integral it
        // contributes weight 1 and offset 0, accounted for below.
        beyond[k] = right;
        beyond[k].centre.w *= one.through;
        beyond[k].sum *= one.through;
        right = Join(integrate, one, right);
        if (integrate) beyond[k] = right;
    }
    float result[per];
    [unroll] for (int j = 0; j < per; ++j) {
        left = Join(integrate, PointFit(operation, start + j, -1, count), left);
        if (integrate) {
            float2 both = left.centre.xy + beyond[j].centre.xy;
            // Both directions include the centre. Its contribution to the
            // integral is zero and to the column mean is its own offset.
            if (operation == AVERAGE_COLUMN) both.y -= trend[min(start + j, count - 1)];
            result[j] = both.y / max(both.x - 1.0f, 1.0f);
        } else {
            Fit whole = left;
            whole.through = 1.0f;
            result[j] = TiltChange(Join(false, whole, beyond[j]), unit);
        }
    }
    // Finish reading all input values before replacing them with the results.
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (int u = 0; u < per; ++u) {
        if (start + u < count) trend[start + u] = result[u];
    }
    GroupMemoryBarrierWithGroupSync();
}

void FitRow(uint thread, uint row) {
    uint count = min(cells.x, (uint)LINE_LIMIT);
    EACH(a, count) {
        float2 place = float2(a + 0.5f, 2u * row + 1.0f);
        float depth = Kept.SampleLevel(Linear, place / (float2)cells, 0) / State[0].scale;
        line_depth[a] = depth;
        trend[a] = Layout(depth - State[0].far_end / State[0].scale, Shapes.SampleLevel(Linear, place / (2.0f * (float2)size), 0));
    }
    GroupMemoryBarrierWithGroupSync();
    ScanLine(thread, (int)count, (in_front + behind) * State[0].page / 200.0f * (float)cells.x, FIT_ROW);
    ScanLine(thread, (int)count, 0.0f, INTEGRATE_ROW);
    EACH(c, size.x) {
        uint x = 2u * c, y = min(x + 1u, count - 1u);
        SlopesOut[uint2(c, row)] = float4(trend[x], line_depth[x], trend[y], line_depth[y]);
    }
}

// Pack both columns back to back. They share one scan and no transmission.
void AverageColumn(uint thread, uint column) {
    uint count = min(size.y, (uint)(LINE_LIMIT / 2));
    EACH(a, count) {
        float4 pairValue = TrendIn[uint2(column, a)];
        line_depth[a] = pairValue.y;
        trend[a] = pairValue.x;
        line_depth[a + count] = pairValue.w;
        trend[a + count] = pairValue.z;
    }
    GroupMemoryBarrierWithGroupSync();
    ScanLine(thread, (int)(2u * count), 0.0f, AVERAGE_COLUMN);
    EACH(c, count) SlopesOut[uint2(column, c)] = float4(trend[c], line_depth[c], trend[c + count], line_depth[c + count]);
}

float Correction(uint2 cell, float depth) {
    float y = 0.5f * cell.y - 0.25f;
    int2 p = int2(cell.x / 2u, (int)floor(y));
    float4 v = TrendIn[int2(p.x, max(0, p.y))];
    float4 w = TrendIn[int2(p.x, min((int)size.y - 1, p.y + 1))];
    float2 a = (cell.x & 1u) != 0u ? v.zw : v.xy;
    float2 b = (cell.x & 1u) != 0u ? w.zw : w.xy;
    float2 weight = float2(1.0f - frac(y), frac(y)) / (0.01f + abs(float2(a.y, b.y) - depth));
    return dot(float2(a.x, b.x), weight) / dot(weight,1.0f);
}

float Shift(uint2 cell) {
    DepthFieldState state = State[0];
    float depth = Kept[cell] / state.scale;
    float t = depth - state.far_end / state.scale;
    float shape = Shapes.SampleLevel(Linear, ((float2)cell + 0.5f) / (2.0f * (float2)size), 0.0f);
    float y = Layout(t, shape);
    float percent = in_front + behind;
    float scene = SceneRates(percent).x;
    y += Correction(cell, depth) * DepthFieldStep(0.0f, 0.3f * scene, y);
    float tail = 0.02f * scene;
    if (y < tail) y = tail * exp((y - tail) / tail);
    return clamp((percent * y - behind) * state.page / 200.0f, -V2_SHIFT_LIMIT, V2_SHIFT_LIMIT);
}

[numthreads(LINE_THREADS, 1, 1)]
void depth_main(uint thread : SV_GroupIndex, uint3 group : SV_GroupID) {
    if (mode == 0u) {
        FitRow(thread, group.x);
    } else if (mode == 1u) {
        AverageColumn(thread, group.x);
    } else {
        uint2 cell = group.xy * uint2(32u, 8u) + uint2(thread % 32u, thread / 32u);
        if (all(cell < cells)) Output[cell] = Shift(cell);
    }
}
