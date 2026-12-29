// How far a thing's shift reaches, before the pull-in works with the shifts.
//
// Two cells beyond the thing all round, because the network's outline often lies a little inside it.
// Where at most eight rows are then left between two near things, they go along with them. Everywhere
// else the shift steps cleanly from one row to the next: a thing keeps its own shift up to its tip,
// and the background right above it keeps the background's.
//
// One group per column of the whole field; around a video region the picture's edge goes on.
#include "include/depth_field.hlsl"

Texture2D<float> Shift : register(t0);
StructuredBuffer<DepthFieldState> State : register(t1);
RWTexture2D<float> Output : register(u0);                   // field positions
RWStructuredBuffer<uint> Nearest : register(u1);

#define LINE_LIMIT 2080
#define LINE_THREADS 256
#define EACH_CELL(i, k, count) [loop] for (uint i = thread, k = 0u; i < count; i += LINE_THREADS, ++k)
groupshared float line_cells[2][LINE_LIMIT];
groupshared uint group_nearest;
static const int CLOSED_ROWS = 4;                           // to either side

[numthreads(LINE_THREADS, 1, 1)]
void main(uint thread : SV_GroupIndex, uint3 group : SV_GroupID) {
    uint count = min(cells.y, (uint)LINE_LIMIT);
    int last = (int)count - 1, last_x = (int)cells.x - 1;
    int x = clamp((int)group.x - (int)field_origin.x, 0, last_x);
    if (thread == 0u) group_nearest = 0u;

    // Five by five cells without the corners: three rows with two cells to each side, two with one.
    EACH_CELL(a, ka, count) {
        float beside = max(Shift[int2(x, a)], max(Shift[int2(max(x - 1, 0), a)], Shift[int2(min(x + 1, last_x), a)]));
        line_cells[1][a] = beside;
        line_cells[0][a] = max(beside, max(Shift[int2(max(x - 2, 0), a)], Shift[int2(min(x + 2, last_x), a)]));
    }
    GroupMemoryBarrierWithGroupSync();
    float most[9] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    float highest = -1.0f;
    EACH_CELL(b, kb, count) {
        int row = (int)b;
        float near_rows = max(line_cells[0][row], max(line_cells[0][max(row - 1, 0)], line_cells[0][min(row + 1, last)]));
        most[kb] = max(near_rows, max(line_cells[1][max(row - 2, 0)], line_cells[1][min(row + 2, last)]));
        highest = max(highest, most[kb]);
    }
    float nearness = saturate((highest - DepthFieldFarShift(State[0].page)) / NEAR_SHIFT);
    InterlockedMax(group_nearest, asuint(nearness));
    GroupMemoryBarrierWithGroupSync();
    if (thread == 0u) InterlockedMax(Nearest[0], group_nearest);
    EACH_CELL(c, kc, count) line_cells[0][c] = most[kc];
    GroupMemoryBarrierWithGroupSync();

    // The highest of nine rows, and of those the lowest: only narrow gaps are left higher than before.
    EACH_CELL(i, k, count) {
        float value = line_cells[0][i];
        [unroll] for (int r = 1; r <= CLOSED_ROWS; ++r) {
            value = max(value, max(line_cells[0][max((int)i - r, 0)], line_cells[0][min((int)i + r, last)]));
        }
        line_cells[1][i] = value;
    }
    GroupMemoryBarrierWithGroupSync();
    EACH_CELL(d, kd, field_cells.y) {
        int row = clamp((int)d - (int)field_origin.y, 0, last);
        float value = line_cells[1][row];
        [unroll] for (int s = 1; s <= CLOSED_ROWS; ++s) {
            value = min(value, min(line_cells[1][max(row - s, 0)], line_cells[1][min(row + s, last)]));
        }
        Output[uint2(group.x, d)] = value;
    }
}
