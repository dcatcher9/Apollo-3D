// From the calmed depth to one shift per cell.
//
//   t = (depth - far end) / scale            one fixed camera: the scene keeps its scale
//   y = t - 0.32 sin(2 pi t) / (2 pi)        the middle of the scene gets a third more depth
//   y + r c                                  c: weak shapes inside surfaces made stronger
//
// c is the solution of one equation over the whole picture (depth_field_solve_cs.hlsl):
// slopes inside a surface are to grow by a gain that is large for weak and small for strong ones,
// outlines hold c at zero on both sides, so rims and background stay where the curve puts them.
// Sideways and up and down count alike, so what is round stays round. Only a floor or a ceiling,
// whose slope up and down goes on the same way all around, is no shape: it asks for nothing.
// Shapes are wide and soft, so all of this looks at means over two by two cells.
//
//   slopes_main   steps to the next place, right and down, and how far each stays on one surface
//   blur_main     those steps, mean over a neighbourhood inside the surface (mode 0 rows, 1 columns)
//   rims_main     outlines and slopes up and down on every fourth cell
//   spread_main   outlines made wide and soft, slopes summed up around (mode 0, 1 widen; 2, 3 soften)
//   wish_main     the equation: links, how firmly each place is held at zero, and its right side
//   depth_main    curve, shapes, soft ends, strength
#include "include/depth_field.hlsl"

Texture2D<float> Kept : register(t0);
StructuredBuffer<DepthFieldState> State : register(t1);
Texture2D<float4> Slopes : register(t2);                    // step right x share, share, step down x share, share
Texture2D<float4> Smooth : register(t3);
Texture2D<float4> Rims : register(t4);                      // outline; steps down summed up; the same without their signs
Texture2D<float> Shapes : register(t5);
SamplerState Linear : register(s0);

RWTexture2D<float4> SlopesOut : register(u0);               // slopes, rims or links
RWTexture2D<float> Output : register(u1);

static const float WEAKEST_GAIN = 12.0f;                    // of the weakest slopes; falls to 1 around SLOPE
static const float SLOPE = 0.016f;                          // from one place to the next, two cells on
static const float REACH = 20.0f;                           // shapes wider than this many places gain little
static const float RIM_SHARE = 0.2f;                        // right beside an outline only this much is added
static const float SHAPE_LIMIT = 0.25f;
static const float NEAR_SURFACE = 0.15f;                    // beyond the near end a surface comes at most this much closer
static const float NEAR_END = 0.25f;                        // and with its shapes at most this much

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

// A bell, two weights per sample.
static const float2 BELL[4] = {float2(0.0000000f, 0.1996756f), float2(1.4073334f, 0.2973225f), float2(3.2942150f, 0.0918483f), float2(5.2018132f, 0.0109913f)};

float4 Bell(Texture2D<float4> from, uint2 place, float2 along) {
    float2 middle = ((float2)place + 0.5f) / (float2)size;
    along /= (float2)size;
    float4 sum = from.SampleLevel(Linear, middle, 0.0f) * BELL[0].y;
    [unroll] for (uint i = 1u; i < 4u; ++i) {
        sum += (from.SampleLevel(Linear, middle + along * BELL[i].x, 0.0f) + from.SampleLevel(Linear, middle - along * BELL[i].x, 0.0f)) * BELL[i].y;
    }
    return sum;
}

[numthreads(8, 8, 1)]
void blur_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    SlopesOut[id.xy] = Bell(Slopes, id.xy, mode == 0u ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f));
}

// The strongest outline at any of its four sides.
float Rim(int2 place) {
    float4 here = Slopes[place];
    float left = Slopes[int2(max(place.x - 1, 0), place.y)].y;
    float above = Slopes[int2(place.x, max(place.y - 1, 0))].w;
    return 1.0f - min(min(here.y, left), min(here.w, above));
}

[numthreads(8, 8, 1)]
void rims_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= coarse)) return;
    float3 sum = 0.0f;
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        int2 place = min(2 * (int2)id.xy + int2(i & 1u, i >> 1u), (int2)size - 1);
        float down = Slopes[place].z;
        sum += 0.25f * float3(Rim(place), down, abs(down));
    }
    SlopesOut[id.xy] = float4(sum, 0.0f);
}

[numthreads(8, 8, 1)]
void spread_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 along = (mode & 1u) == 0u ? int2(1, 0) : int2(0, 1);
    if (mode >= 2u) {
        SlopesOut[id.xy] = Bell(Rims, id.xy, (float2)along);
        return;
    }
    float most = 0.0f;
    float2 around = 0.0f;
    [unroll] for (int k = -5; k <= 5; ++k) {
        most = max(most, Rims[clamp((int2)id.xy + k * along, 0, (int2)size - 1)].x);
        around += Rims[(int2)id.xy + 3 * k * along].yz;
    }
    SlopesOut[id.xy] = float4(most, around / 11.0f, 0.0f);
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

// What the step from this place to the next one, to the right or down, still lacks. At the
// picture's sides the step goes on, so a plain floor, wall or meadow asks for nothing at all.
float Lack(int2 place, bool down) {
    int2 along = down ? int2(0, 1) : int2(1, 0);
    place = clamp(place, 0, (int2)size - 1 - along);
    int2 next = place + along;
    float2 here = Slope(place), beside = Slope(next);
    float step = down ? here.y : here.x;
    float slope = length(float2(step, 0.5f * (down ? here.x + beside.x : here.y + beside.y)));
    float gain = SLOPE * log(1.0f + WEAKEST_GAIN * slope / SLOPE) / max(slope, 1.0e-7f);
    float4 rims = Around(place);
    float share = min(RimShare(rims), RimShare(Around(next)));
    // All steps down of one sign: a floor. As many of either: a shape.
    if (down) share *= 1.0f - saturate(abs(rims.y) / max(rims.z, 1.0e-7f));
    return max(gain - 1.0f, 0.0f) * step * share * (down ? Slopes[place].w : Slopes[place].y);
}

[numthreads(8, 8, 1)]
void wish_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    int2 place = (int2)id.xy;
    float2 on = id.xy + 1u < size ? 1.0f : 0.0f, back = id.xy > 0u ? 1.0f : 0.0f;
    float tie = 4.0f * Rim(place) + 1.0f / (REACH * REACH);
    SlopesOut[place] = float4(on, tie, 1.0f / (on.x + on.y + back.x + back.y + tie));
    Output[place] = Lack(place - int2(1, 0), false) - Lack(place, false) + Lack(place - int2(0, 1), true) - Lack(place, true);
}

[numthreads(8, 8, 1)]
void depth_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= cells)) return;
    DepthFieldState state = State[0];
    float t = (Kept[id.xy] - state.far_end) / state.scale;
    float u = saturate(t);
    float y = u - 0.32f / 6.2831853f * sin(6.2831853f * u) + 0.68f * (t - u);

    float shape = Shapes.SampleLevel(Linear, ((float2)id.xy + 0.5f) / (2.0f * (float2)size), 0.0f);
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
