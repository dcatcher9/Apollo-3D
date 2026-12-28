// From the calmed depth to one shift per cell.
//
//   t = (depth - far end) / scale            one fixed camera: the scene keeps its scale
//   y = t - 0.32 sin(2 pi t) / (2 pi)        the middle of the scene gets a third more depth
//   y + r c                                  c: weak shapes inside surfaces made stronger
//
// c is the solution of one equation over the whole picture (depth_field_shape_solve_cs.hlsl):
// slopes inside a surface are to grow by a gain that is large for weak and small for strong ones,
// outlines hold c at zero on both sides, so rims and background stay where the curve puts them.
// Sideways and up and down count alike, so what is round stays round. Only a floor or a ceiling,
// whose slope up and down goes on the same way all around, is no shape: it asks for nothing.
//
//   slopes_main   steps to the next cell, right and down, and how far each stays on one surface
//   blur_main     those steps, mean over a neighbourhood inside the surface (mode 0 rows, 1 columns)
//   rims_main     outlines and slopes up and down on every fourth cell
//   spread_main   outlines made wide and soft, slopes summed up around (mode 0, 1 widen; 2, 3 soften)
//   wish_main     the right side of the equation and how firmly each cell is held at zero
//   depth_main    curve, shapes, soft ends, strength
#include "include/depth_field.hlsl"

Texture2D<float> Kept : register(t0);
StructuredBuffer<DepthFieldState> State : register(t1);
Texture2D<float4> Slopes : register(t2);                    // step right x share, share, step down x share, share
Texture2D<float4> Smooth : register(t3);
Texture2D<float4> Rims : register(t4);                      // outline; steps down summed up; the same without their signs
Texture2D<float> Shapes : register(t5);
SamplerState Linear : register(s0);

RWTexture2D<float4> SlopesOut : register(u0);               // slopes or rims
RWTexture2D<float> Output : register(u1);
RWTexture2D<float> Hold : register(u2);

static const float WEAKEST_GAIN = 12.0f;                    // of the weakest slopes; falls to 1 around SLOPE
static const float SLOPE = 0.008f;
static const float REACH = 40.0f;                           // shapes wider than this many cells gain little
static const float RIM_SHARE = 0.2f;                        // right beside an outline only this much is added
static const float SHAPE_LIMIT = 0.25f;
static const float NEAR_SURFACE = 0.15f;                    // beyond the near end a surface comes at most this much closer
static const float NEAR_END = 0.25f;                        // and with its shapes at most this much

int2 Inside(int2 cell) {
    return clamp(cell, 0, (int2)cells - 1);
}

// An outline: the depth changes over nine cells by more than a slope inside a surface can.
float Jump(int2 cell, int2 along) {
    float change = abs(Kept[Inside(cell + 4 * along)] - Kept[Inside(cell - 4 * along)]) / State[0].scale;
    return DepthFieldStep(0.06f, 0.16f, change);
}

float2 Step(int2 cell, int2 along) {
    // The last cell has no neighbour beyond it and repeats the last step.
    cell = min(cell, (int2)cells - 1 - along);
    float share = 1.0f - max(Jump(cell, along), Jump(cell + along, along));
    return float2((Kept[Inside(cell + along)] - Kept[Inside(cell)]) / State[0].scale * share, share);
}

[numthreads(8, 8, 1)]
void slopes_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= cells)) return;
    SlopesOut[id.xy] = float4(Step((int2)id.xy, int2(1, 0)), Step((int2)id.xy, int2(0, 1)));
}

// A bell of 4 cells, two weights per sample.
static const float2 WIDE_BELL[8] = {
    float2(0.0f, 0.09980693f), float2(1.4765797f, 0.18481549f), float2(3.4455295f, 0.13587418f),
    float2(5.4148988f, 0.07809751f), float2(7.3849121f, 0.03509216f), float2(9.3557749f, 0.01232580f),
    float2(11.3276683f, 0.00338377f), float2(13.0f, 0.00050762f)
};

[numthreads(8, 8, 1)]
void blur_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= cells)) return;
    float2 along = (mode == 0u ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f)) / (float2)cells;
    float2 place = ((float2)id.xy + 0.5f) / (float2)cells;
    float4 sum = Slopes.SampleLevel(Linear, place, 0.0f) * WIDE_BELL[0].y;
    [unroll] for (uint i = 1u; i < 8u; ++i) {
        sum += (Slopes.SampleLevel(Linear, place + along * WIDE_BELL[i].x, 0.0f) +
                Slopes.SampleLevel(Linear, place - along * WIDE_BELL[i].x, 0.0f)) * WIDE_BELL[i].y;
    }
    SlopesOut[id.xy] = sum;
}

// The strongest outline at any of a cell's four sides.
float Rim(int2 cell) {
    float4 here = Slopes[cell];
    float left = Slopes[int2(max(cell.x - 1, 0), cell.y)].y;
    float above = Slopes[int2(cell.x, max(cell.y - 1, 0))].w;
    return 1.0f - min(min(here.y, left), min(here.w, above));
}

[numthreads(8, 8, 1)]
void rims_main(uint3 id : SV_DispatchThreadID) {
    uint2 begin = 4u * id.xy;
    if (any(begin >= cells)) return;
    uint2 end = min(begin + 4u, cells);
    float3 sum = 0.0f;
    [loop] for (uint y = begin.y; y < end.y; ++y) {
        [loop] for (uint x = begin.x; x < end.x; ++x) {
            float down = Slopes[int2(x, y)].z;
            sum += float3(Rim(int2(x, y)), down, abs(down));
        }
    }
    uint2 part = end - begin;
    SlopesOut[id.xy] = float4(sum / (float)(part.x * part.y), 0.0f);
}

static const float2 NARROW_BELL[5] = {
    float2(0.0f, 0.15967594f), float2(1.4402864f, 0.26334800f), float2(3.3635475f, 0.12211849f),
    float2(5.2931778f, 0.03057316f), float2(7.2314752f, 0.00412237f)
};

[numthreads(8, 8, 1)]
void spread_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 along = (mode & 1u) == 0u ? int2(1, 0) : int2(0, 1);
    if (mode < 2u) {
        float most = 0.0f;
        float2 around = 0.0f;
        [unroll] for (int k = -5; k <= 5; ++k) {
            most = max(most, Rims[clamp((int2)id.xy + k * along, 0, (int2)size - 1)].x);
            around += Rims[(int2)id.xy + 3 * k * along].yz;
        }
        SlopesOut[id.xy] = float4(most, around / 11.0f, 0.0f);
        return;
    }
    float2 place = ((float2)id.xy + 0.5f) / (float2)size;
    float2 hop = (float2)along / (float2)size;
    float4 sum = Rims.SampleLevel(Linear, place, 0.0f) * NARROW_BELL[0].y;
    [unroll] for (uint i = 1u; i < 5u; ++i) {
        sum += (Rims.SampleLevel(Linear, place + hop * NARROW_BELL[i].x, 0.0f) +
                Rims.SampleLevel(Linear, place - hop * NARROW_BELL[i].x, 0.0f)) * NARROW_BELL[i].y;
    }
    SlopesOut[id.xy] = sum;
}

float4 Around(int2 cell) {
    return Rims.SampleLevel(Linear, ((float2)cell + 0.5f) / (4.0f * (float2)size), 0.0f);
}

float RimShare(float4 rims) {
    return RIM_SHARE + (1.0f - RIM_SHARE) * (1.0f - saturate(rims.x));
}

float2 Slope(int2 cell) {
    float4 smooth = Smooth[cell];
    return smooth.xz / max(smooth.yw, 0.02f);
}

// What the step from this cell to the next one, to the right or down, still lacks. At the picture's
// sides the step goes on, so a plain floor, wall or meadow asks for nothing at all.
float Lack(int2 cell, bool down) {
    int2 along = down ? int2(0, 1) : int2(1, 0);
    cell = clamp(cell, 0, (int2)cells - 1 - along);
    int2 next = cell + along;
    float2 here = Slope(cell), beside = Slope(next);
    float step = down ? here.y : here.x;
    float slope = length(float2(step, 0.5f * (down ? here.x + beside.x : here.y + beside.y)));
    float gain = SLOPE * log(1.0f + WEAKEST_GAIN * slope / SLOPE) / max(slope, 1.0e-7f);
    float4 rims = Around(cell);
    float share = min(RimShare(rims), RimShare(Around(next)));
    // All steps down of one sign: a floor. As many of either: a shape.
    if (down) share *= 1.0f - saturate(abs(rims.y) / max(rims.z, 1.0e-7f));
    return max(gain - 1.0f, 0.0f) * step * share * (down ? Slopes[cell].w : Slopes[cell].y);
}

[numthreads(8, 8, 1)]
void wish_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= cells)) return;
    int2 cell = (int2)id.xy;
    Output[cell] = Lack(cell - int2(1, 0), false) - Lack(cell, false) + Lack(cell - int2(0, 1), true) - Lack(cell, true);
    Hold[cell] = Rim(cell) + 1.0f / (REACH * REACH);
}

[numthreads(8, 8, 1)]
void depth_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= cells)) return;
    DepthFieldState state = State[0];
    float t = (Kept[id.xy] - state.far_end) / state.scale;
    float u = saturate(t);
    float y = u - 0.32f / 6.2831853f * sin(6.2831853f * u) + 0.68f * (t - u);

    float shape = Shapes[id.xy];
    shape = sign(shape) * SHAPE_LIMIT * log(1.0f + abs(shape) / SHAPE_LIMIT);
    shape *= DepthFieldStep(0.0f, 0.3f, saturate(y));
    float total = in_front + behind;
    shape *= clamp(sqrt(5.0f / max(total, 0.1f)), 0.5f, 2.0f);

    // Nothing is ever cut flat, it only comes closer and closer to the ends. The surface alone never
    // gets all the way to the near one: the rest is left to the shapes on it, so that a face in front
    // of everything keeps its nose.
    float surface = 1.0f;
    if (y > 1.0f) y = surface = 1.0f + NEAR_SURFACE * (1.0f - exp((1.0f - y) / NEAR_SURFACE));
    y += shape;
    float room = 1.0f + NEAR_END - surface;
    if (y > surface) y = surface + room * tanh((y - surface) / room);
    // The far tail is a mean. Approach zero from above so even deeper points respect Behind.
    else if (y < 0.02f) y = 0.02f * exp((y - 0.02f) / 0.02f);
    Output[id.xy] = clamp((total * y / 1.15f - behind) * state.page * window / 200.0f, -V2_SHIFT_LIMIT, V2_SHIFT_LIMIT);
}
