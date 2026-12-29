// From the calmed depth to one shift per cell.
//
//   t = (depth - far end) / scale            one fixed camera: the scene keeps its scale
//   t + raise                                thin near things do not sag, see RaiseRow()
//   y = t - 0.32 sin(2 pi t) / (2 pi)        the middle of the scene gets a third more depth
//   y + r c                                  c: weak shapes inside surfaces made stronger,
//                                            r: the more the shallower the setting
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
//   depth_main    how far thin near things are raised: found along the rows (mode 0) and made even
//                 along the columns (mode 1); curve, shapes, soft ends, strength (mode 2)
#include "include/depth_field.hlsl"

Texture2D<float> Kept : register(t0);
StructuredBuffer<DepthFieldState> State : register(t1);
Texture2D<float4> Slopes : register(t2);                    // step right x share, share, step down x share, share
Texture2D<float4> Smooth : register(t3);
Texture2D<float4> Rims : register(t4);                      // outline; steps down summed up; the same without their signs
Texture2D<float> Shapes : register(t5);
Texture2D<float4> Raised : register(t6);                    // by how much; the depth there; after mode 0 the width
SamplerState Linear : register(s0);

RWTexture2D<float4> SlopesOut : register(u0);               // slopes, rims, links or Raised
RWTexture2D<float> Output : register(u1);

static const float WEAKEST_GAIN = 12.0f;                    // of the weakest slopes; falls to 1 around SLOPE
static const float SLOPE = 0.016f;                          // from one place to the next, two cells on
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

// A triangular filter is two seven-place means. Its response cannot change sign.
// Each off-centre bilinear tap combines two adjacent weights, covering all 13 places.
static const float2 TAPS[4] = {
    float2(0.0f,          7.0f / 49.0f),
    float2(16.0f / 11.0f, 11.0f / 49.0f),
    float2(24.0f / 7.0f,  7.0f / 49.0f),
    float2(16.0f / 3.0f,  3.0f / 49.0f)
};

float4 SmoothLine(Texture2D<float4> from, uint2 place, float2 along) {
    float2 middle = ((float2)place + 0.5f) / (float2)size;
    along /= (float2)size;
    float4 sum = from.SampleLevel(Linear, middle, 0.0f) * TAPS[0].y;
    [unroll] for (uint i = 1u; i < 4u; ++i) {
        float2 offset = along * TAPS[i].x;
        sum += (from.SampleLevel(Linear, middle + offset, 0.0f) + from.SampleLevel(Linear, middle - offset, 0.0f)) * TAPS[i].y;
    }
    return sum;
}

[numthreads(8, 8, 1)]
void blur_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= size)) return;
    SlopesOut[id.xy] = SmoothLine(Slopes, id.xy, mode == 0u ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f));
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
        SlopesOut[id.xy] = SmoothLine(Rims, id.xy, (float2)along);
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
    // A fixed tie can pull the middle of a broad, shallow crown below its steeper sides.
    // Let the correction reach across gentle slopes. Keep a small tie even on a plane
    // to anchor the solve, and keep the full outline constraint at every slope.
    float2 slope = Slope(place);
    float strength = saturate(0.01f + dot(slope, slope) / (FULL_TIE_SLOPE * FULL_TIE_SLOPE));
    float tie = 4.0f * Rim(place) + strength / (REACH * REACH);
    SlopesOut[place] = float4(on, tie, 1.0f / (on.x + on.y + back.x + back.y + tie));
    Output[place] = Lack(place - int2(1, 0), false) - Lack(place, false) + Lack(place - int2(0, 1), true) - Lack(place, true);
}

// A thing is hardly deeper than it is wide, yet the network lets thin near things sag towards an
// outline, often on one side only. One eye would then see them wide and the other one narrow. So
// where a thing has an outline on both sides and stands in front of both, its shift falls from its
// nearest part by no more than THIN_SLOPE. The rest is added to the depth, on every second cell.
static const float THIN = 0.03f;                            // of the picture's width; from twice that on a thing is broad
static const float THIN_SLOPE = 0.04f;                      // cells of shift per cell
static const float OUTLINE_FROM = 0.03f;                    // depth from one place to the next: still one surface
static const float OUTLINE_TO = 0.07f;                      // an outline
static const float TAPER = 0.5f;                            // see RaiseColumn()

#define LINE_LIMIT 1040
#define LINE_THREADS 256
#define EACH(i, count) [loop] for (uint i = thread; i < count; i += LINE_THREADS)
groupshared float line_depth[LINE_LIMIT];
// In half floats: the highest value that comes here and what it loses on the way to the next place;
// the way to the nearest outline, back and on.
groupshared uint2 line_carried[2][LINE_LIMIT];

uint Halves(float2 values) {
    uint2 halves = f32tof16(values);
    return halves.x | halves.y << 16;
}

float2 Halves(uint packed) {
    return f16tof32(uint2(packed & 0xffffu, packed >> 16));
}

float Outline(float change) {
    return DepthFieldStep(OUTLINE_FROM, OUTLINE_TO, change);
}

// Hops of 1, 2, 4 .. 64 places, more than twice THIN in the widest picture.
void Carry(uint thread, uint count) {
    [unroll] for (uint turn = 0u; turn < 7u; ++turn) {
        uint from = turn & 1u, hop = 1u << turn;
        EACH(i, count) {
            float2 value = Halves(line_carried[from][i].x), way = Halves(line_carried[from][i].y);
            float loss = value.y;
            if (i >= hop) {
                uint2 back = line_carried[from][i - hop];
                value.x = max(value.x, Halves(back.x).x - Halves(back.x).y);
                way.x = min(way.x, Halves(back.y).x + (float)hop);
            }
            if (i + hop < count) {
                uint2 on = line_carried[from][i + hop];
                value = float2(max(value.x, Halves(on.x).x - loss), min(loss + Halves(on.x).y, 60.0f));
                way.y = min(way.y, Halves(on.y).y + (float)hop);
            }
            line_carried[1u - from][i] = uint2(Halves(value), Halves(way));
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

void RaiseRow(uint thread, uint row) {
    uint count = min(size.x, (uint)LINE_LIMIT);
    int last = (int)count - 1;
    float broad = 2.0f * THIN * (float)count;
    float unit = SceneDepth(in_front + behind) * State[0].page / 200.0f * (float)cells.x;    // cells of shift per 1 of depth
    EACH(a, count) line_depth[a] = Depth(int2(a, row));
    GroupMemoryBarrierWithGroupSync();
    EACH(b, count) {
        float here = line_depth[b], back = line_depth[max((int)b - 1, 0)], on = line_depth[min((int)b + 1, last)];
        float loss = 2.0f * THIN_SLOPE / max(unit, 1.0e-3f) + 4.0f * Outline(abs(on - here));
        line_carried[0][b] = uint2(Halves(float2(here, loss)), Halves(broad * (1.0f - float2(Outline(here - back), Outline(here - on)))));
    }
    GroupMemoryBarrierWithGroupSync();
    Carry(thread, count);
    EACH(c, count) {
        float here = line_depth[c], highest = Halves(line_carried[1][c].x).x;
        float2 way = Halves(line_carried[1][c].y);
        float beyond = max(line_depth[max((int)((float)c - way.x) - 3, 0)], line_depth[min((int)((float)c + way.y) + 3, last)]);
        float width = lerp(1.0f, min((way.x + way.y) / broad, 1.0f), Outline(highest - beyond));
        SlopesOut[uint2(c, row)] = float4(max(highest - here, 0.0f), here, width, 0.0f);
    }
}

// A thing counts as wide as its widest part, less TAPER for every place up or down to there. So the
// top of a head is not thin, and an arm turns from thin to broad over many rows, not in one step.
void RaiseColumn(uint thread, uint column) {
    uint count = min(size.y, (uint)LINE_LIMIT);
    float taper = TAPER / (2.0f * THIN * (float)size.x);
    EACH(a, count) {
        float4 here = Raised[uint2(column, a)], on = Raised[uint2(column, min(a + 1u, count - 1u))];
        line_carried[0][a] = uint2(Halves(float2(here.z, taper + 4.0f * Outline(abs(on.y - here.y)))), 0u);
    }
    GroupMemoryBarrierWithGroupSync();
    Carry(thread, count);
    EACH(b, count) {
        float2 here = Raised[uint2(column, b)].xy;
        float width = Halves(line_carried[1][b].x).x;
        SlopesOut[uint2(column, b)] = float4(here.x * (1.0f - DepthFieldStep(0.5f, 1.0f, width)), here.y, 0.0f, 0.0f);
    }
}

// For one cell: of the four places around it those at its own depth count.
float Raise(uint2 cell, float depth) {
    float2 place = ((float2)cell + 0.5f) / (2.0f * (float2)size), part = frac(0.5f * (float2)cell - 0.25f);
    float4 raises = Raised.GatherRed(Linear, place), depths = Raised.GatherGreen(Linear, place);
    float4 share = float4(1.0f - part.x, part.x, part.x, 1.0f - part.x) * float4(part.y, part.y, 1.0f - part.y, 1.0f - part.y);
    share /= 0.01f + abs(depths - depth);
    share /= dot(share, 1.0f);
    return clamp(dot(raises + depths, share) - depth, 0.0f, dot(raises, share));
}

float Shift(uint2 cell) {
    DepthFieldState state = State[0];
    float depth = Kept[cell] / state.scale;
    float t = depth - state.far_end / state.scale + Raise(cell, depth);
    float u = saturate(t);
    float y = u - 0.32f / 6.2831853f * sin(6.2831853f * u) + 0.68f * (t - u);

    float shape = Shapes.SampleLevel(Linear, ((float2)cell + 0.5f) / (2.0f * (float2)size), 0.0f);
    shape = sign(shape) * Slower(abs(shape), STRONG_SHAPE);
    shape *= DepthFieldStep(0.0f, 0.3f, saturate(y));
    // The nearer a body stands, the rounder the same relief looks. So relief takes a larger part of a
    // shallow setting than of a deep one.
    float total = in_front + behind, percent = SceneDepth(total);
    shape *= 0.75f + 2.4f * rsqrt(1.0f + total * total);

    // Nothing is cut flat and nothing stops at the near end. The surface slows down by itself, and so
    // do the shapes on it, so that a face in front of everything keeps its nose.
    float surface = 1.0f;
    if (y > 1.0f) y = surface = 1.0f + Slower(y - 1.0f, NEAR_SURFACE);
    y += shape;
    if (y > surface) y = surface + Slower(y - surface, NEAR_SHAPE);
    // The far tail is a mean. Approach zero from above so even deeper points respect Behind.
    else if (y < 0.02f) y = 0.02f * exp((y - 0.02f) / 0.02f);
    return clamp((percent * y - behind) * state.page / 200.0f, -V2_SHIFT_LIMIT, V2_SHIFT_LIMIT);
}

[numthreads(LINE_THREADS, 1, 1)]
void depth_main(uint thread : SV_GroupIndex, uint3 group : SV_GroupID) {
    if (mode == 0u) {
        RaiseRow(thread, group.x);
    } else if (mode == 1u) {
        RaiseColumn(thread, group.x);
    } else {
        uint2 cell = group.xy * uint2(32u, 8u) + uint2(thread % 32u, thread / 32u);
        if (all(cell < cells)) Output[cell] = Shift(cell);
    }
}
