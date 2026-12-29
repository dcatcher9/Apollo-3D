// One field per eye, in output rows: where does a cell of the row that is shown here go in this eye?
//
// The renderer looks backwards: out(x) = x - eye_sign * field(x), left eye_sign -1, right +1. So
// the left field is shift + pull-in, the right one shift - pull-in. Beside a near thing the field
// falls from the thing's value to the background's by a slope below one, so that every output
// place has one origin: steep where the thing covers the background, gently where the eye looks
// behind it. Where one of the two source rows belongs to a thing and the other does not, there is
// nothing half way between them, and the closer row alone counts.
//
// Written in field positions, left eye in the upper half, right eye in the lower half.
#include "include/depth_field.hlsl"

Texture2D<float> Base : register(t0);                       // widened shifts, field positions
Texture2D<float> PullIn : register(t1);                     // cells
Texture2D<float> Rows : register(t2);                       // depth_field_height_cs.hlsl, rows_main
SamplerState Linear : register(s0);
RWTexture2D<float> Eyes : register(u0);

#define LINE_LIMIT 2080
#define LINE_THREADS 256
#define EACH_CELL(i, k, count) [loop] for (uint i = thread, k = 0u; i < count; i += LINE_THREADS, ++k)
groupshared float line_cells[2][LINE_LIMIT];

// Hops of 1, 2, 4 .. 512 cells: 1023 cells at the gentle slope span more than twice the limit.
void Fall(uint thread, uint count, float from_left, float from_right) {
    [unroll] for (uint turn = 0u; turn < 10u; ++turn) {
        uint from = turn & 1u;
        uint hop = 1u << turn;
        EACH_CELL(i, k, count) {
            float value = line_cells[from][i];
            if (i >= hop) value = max(value, line_cells[from][i - hop] - from_left * (float)hop);
            if (i + hop < count) value = max(value, line_cells[from][i + hop] - from_right * (float)hop);
            line_cells[1u - from][i] = value;
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

[numthreads(LINE_THREADS, 1, 1)]
void main(uint thread : SV_GroupIndex, uint3 group : SV_GroupID) {
    uint count = min(cells.x, (uint)LINE_LIMIT);
    float width = (float)cells.x;
    int row = clamp((int)group.x - (int)field_origin.y, 0, (int)cells.y - 1);
    float2 grid = 4.0f * (float2)((cells + 3u) / 4u);
    float right_eye[9] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    EACH_CELL(a, ka, count) {
        float shown = (float)row + Rows.SampleLevel(Linear, ((float2)uint2(a, row) + 0.5f) / grid, 0.0f) * (float)cells.y;
        shown = clamp(shown, 0.0f, (float)cells.y - 1.0f);
        int upper = min((int)shown, max((int)cells.y - 2, 0));
        int lower = min(upper + 1, (int)cells.y - 1);
        float part = shown - (float)upper;
        int2 place = (int2)field_origin + int2(a, 0);
        float above = Base[place + int2(0, upper)], below = Base[place + int2(0, lower)];
        part = lerp(part, round(part), saturate(abs(above - below) * width / V2_ROW_STEP_CELLS - 1.0f));
        float shift = lerp(above, below, part);
        float pull = lerp(PullIn[int2(a, upper)], PullIn[int2(a, lower)], part) / width;
        line_cells[0][a] = clamp(shift + pull, -V2_SHIFT_LIMIT, V2_SHIFT_LIMIT);
        right_eye[ka] = clamp(shift - pull, -V2_SHIFT_LIMIT, V2_SHIFT_LIMIT);
    }
    GroupMemoryBarrierWithGroupSync();
    Fall(thread, count, V2_COVERED_SLOPE / width, V2_SEEN_SLOPE / width);
    EACH_CELL(b, kb, field_cells.x) {
        Eyes[uint2(b, group.x)] = line_cells[0][(uint)clamp((int)b - (int)field_origin.x, 0, (int)count - 1)];
    }
    GroupMemoryBarrierWithGroupSync();
    EACH_CELL(c, kc, count) line_cells[0][c] = right_eye[kc];
    GroupMemoryBarrierWithGroupSync();
    Fall(thread, count, V2_SEEN_SLOPE / width, V2_COVERED_SLOPE / width);
    EACH_CELL(d, kd, field_cells.x) {
        Eyes[uint2(d, group.x + field_cells.y)] = line_cells[0][(uint)clamp((int)d - (int)field_origin.x, 0, (int)count - 1)];
    }
}
