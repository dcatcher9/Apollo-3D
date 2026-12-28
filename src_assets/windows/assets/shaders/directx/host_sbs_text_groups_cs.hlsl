// Which pixels of the picture are letters, and which letters belong to one text?
// No depth and no earlier picture is looked at here.
#include "include/sbs_reprojection_v2_common.hlsl"
#include "include/host_sbs_shared_text_matte.hlsl"
#include "include/host_sbs_text_groups_common.hlsl"

// Two words per neighbourhood of 2 x 2 blocks: its parent, and the covered cells of the text it is
// the root of.
globallycoherent RWTexture2D<uint> Components : register(u0);

// ---- Letters, one bit per pixel ----

groupshared uint rowHasLetters;

// Work is the first list of sizes here: groups of 16 x 16 blocks, then groups of 16 x 16
// neighbourhoods. A picture without letters leaves both empty.
void FinishRow(uint y, uint lane, uint letters) {
    if (lane < Columns()) Store[LettersAt(lane, y)] = letters;
    if (letters) InterlockedOr(rowHasLetters, 1u);
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0u && rowHasLetters) {
        uint old;
        Work.InterlockedOr(0u, (Blocks.x + 15u) / 16u, old);
        Work.InterlockedOr(12u, (Blocks.x + 31u) / 32u, old);
    }
}

// One word per lane; 160 of them are the widest picture, V2_TEXT_BAND_MAX_EXTENT.
// A pixel is a letter if the mask says so and the picture still shows there what the mask was made
// of. A mask may cover only some rows of the picture.
[numthreads(160, 1, 1)]
void rows_main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    if (lane == 0u) rowHasLetters = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint y = group.x, given = y - TextIdentity[10u];
    uint marked = 0u;
    if (lane < Columns() && Table[STEP_SHOWN] != 0u && given < TextIdentity[11u]) {
        [unroll] for (uint i = 0u; i < 32u; ++i)
            marked |= uint(TextMatte.Load(int3(32u * lane + i, given, 0)) != 0u) << i;
    }
    uint letters = marked;
    [loop] while (marked) {
        uint bit = firstbitlow(marked);
        marked &= marked - 1u;
        if (!TextMatteContributor(int2(subtitle_render_source.xy + uint2(32u * lane + bit, y)))) letters &= ~(1u << bit);
    }
    FinishRow(y, lane, letters);
}

// The mask as it is given, for the picture's own size.
[numthreads(160, 1, 1)]
void rows_unchecked_main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    if (lane == 0u) rowHasLetters = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint letters = 0u;
    [unroll] for (uint i = 0u; i < 32u; ++i)
        letters |= uint(TextMatte.Load(int3(32u * lane + i, group.x, 0)) != 0u) << i;
    FinishRow(group.x, lane, letters);
}

// ---- Cells and neighbourhoods ----

// Only connectivity uses neighbourhoods of 2 x 2 blocks. Keeping these neighbours together lets
// short strokes support the same gap estimate. The low 24 bits name a neighbourhood of the field.
// Reversed bits of an odd-stride diagonal index break long serial chains of parents along solid
// rows and columns.
uint Number(uint2 p) { return (reversebits(p.x + 13u * p.y) & 0xff000000u) | ((p.y << 12u) + p.x + 1u); }
uint2 Position(uint id) { return uint2((id - 1u) & 4095u, ((id - 1u) >> 12u) & 4095u); }
uint2 ParentSlot(uint2 p) { return uint2(2u * p.x, p.y); }
uint2 CountSlot(uint2 p) { return ParentSlot(p) + uint2(1, 0); }

[numthreads(16, 16, 1)]
void seed_main(uint3 tid : SV_DispatchThreadID) {
    uint2 p = tid.xy;
    if (any(p >= Blocks)) return;
    uint2 edges[5];
    [unroll] for (uint i = 0u; i < 5u; ++i) edges[i] = FirstPixel(4u * p + i);
    uint cells = 0u, pixels = 0u;
    [unroll] for (uint row = 0u; row < 4u; ++row) {
        [loop] for (uint y = edges[row].y; y < edges[row + 1u].y; ++y) {
            [loop] for (uint column = edges[0].x >> 5u; 32u * column < edges[4].x; ++column) {
                uint word = Store[LettersAt(column, y)];
                if (!word) continue;
                [unroll] for (uint cell = 0u; cell < 4u; ++cell) {
                    uint ink = countbits(word & Span(edges[cell].x, edges[cell + 1u].x, column));
                    pixels += ink;
                    cells |= uint(ink != 0u) << (4u * row + cell);
                }
            }
        }
    }
    Coverage[p] = cells;
    Store[BlockAt(p) + BLOCK_PIXELS] = pixels;
    Store[BlockAt(p) + BLOCK_TOTAL] = 0u;
    if (all((p & 1u) == 0u)) {
        Components[ParentSlot(p / 2u)] = Number(p / 2u);
        Components[CountSlot(p / 2u)] = 0u;
    }
}

// ---- Texts ----

// Coverage is immutable during linking and counting. Out-of-bounds reads return zero.
bool IsInk(int2 p) {
    int2 q = 2 * p;
    return (Coverage[q] | Coverage[q + int2(1, 0)] | Coverage[q + int2(0, 1)] | Coverage[q + int2(1, 1)]) != 0u;
}

// Hook the larger number to the smaller. A competing hook may have won, in which case join its old
// subtree too. The larger number strictly decreases on every retry. There is no wait for a
// different thread or thread group.
void JoinInk(uint a, uint b) {
    [allow_uav_condition] while (a != b) {
        uint hi = max(a, b);
        uint lo = min(a, b);
        uint old;
        InterlockedMin(Components[ParentSlot(Position(hi))], lo, old);
        if (old == hi) break;
        a = old;
        b = lo;
    }
}

// Estimate glyph height near a gap. A narrow stroke's neighbour supplies support for a baseline or
// dot. Cap the search so a tall bar or a stack of lines cannot connect unrelated regions across the
// screen.
uint HeightAt(int2 p) {
    uint h = 1u;
    [unroll] for (int sign = -1; sign <= 1; sign += 2) {
        [loop] for (int k = 1; k <= 8; ++k) {
            int2 q = p + int2(0, k * sign);
            if (!IsInk(q) && !IsInk(q + int2(-1, 0)) && !IsInk(q + int2(1, 0))) break;
            ++h;
        }
    }
    return h;
}

void Bridge(int2 p, int2 step, uint reach, bool along) {
    [loop] for (uint d = 1u; d <= reach; ++d) {
        int2 q = p + step * int(d);
        if (!IsInk(q)) continue;
        // Short gaps reconnect accents, detached strokes and underlines. Larger gaps require local
        // text of a corresponding size: .9 of the letters' height along a line, 1.2 of it between
        // rows, which must also overlap in x.
        bool link = d <= 2u;
        if (!link) {
            uint a = HeightAt(p), b = HeightAt(q);
            // A detached dot or dash carries no useful font size of its own.
            uint heights = min(a, b) <= 2u ? 2u * max(a, b) : a + b;
            // Round allowed gaps to the nearest whole cell.
            link = along ? (d - 1u) * 10u <= 9u * heights + 5u :
                           (d - 1u) * 5u <= 3u * (heights + 2u);
        }
        if (link) JoinInk(Number(p), Number(q));
        break;
    }
}

[numthreads(16, 16, 1)]
void link_main(uint3 tid : SV_DispatchThreadID) {
    int2 p = int2(tid.xy);
    if (any(tid.xy * 2u >= Blocks) || !IsInk(p)) return;
    // A single detached mark can sit one empty cell off a slanted stroke.
    // Add at most one extra diagonal link per detached mark.
    if (!IsInk(p + int2(-1, 0)) && !IsInk(p + int2(1, 0)) &&
        !IsInk(p + int2(0, -1)) && !IsInk(p + int2(0, 1))) {
        [loop] for (int i = 0; i < 8; ++i) {
            int2 offset = (i < 4 ? int2(2, 1) : int2(1, 2)) *
                          int2((i & 1) ? 1 : -1, (i & 2) ? 1 : -1);
            if (IsInk(p + offset)) {
                JoinInk(Number(p), Number(p + offset));
                break;
            }
        }
    }
    Bridge(p, int2(1, 0), 20u, true);
    // Suppress redundant edges inside solid rectangles. The adjacent
    // left pair and both horizontal links already connect these cells.
    if (!IsInk(p + int2(-1, 0)) || !IsInk(p + int2(-1, 1)) || !IsInk(p + int2(0, 1)))
        Bridge(p, int2(0, 1), 10u, false);
    // Diagonal strokes and tilted baselines. Orthogonal neighbours
    // already connect a filled corner, so omit redundant atomic writes.
    if (!IsInk(p + int2(0, 1))) {
        if (IsInk(p + int2(1, 1)) && !IsInk(p + int2(1, 0))) JoinInk(Number(p), Number(p + int2(1, 1)));
        if (IsInk(p + int2(-1, 1)) && !IsInk(p + int2(-1, 0))) JoinInk(Number(p), Number(p + int2(-1, 1)));
    }
}

[numthreads(16, 16, 1)]
void flatten_main(uint3 tid : SV_DispatchThreadID) {
    uint2 p = tid.xy;
    uint2 q = p * 2u;
    if (any(q >= Blocks)) return;
    // Count bits, not pixels or rectangles. All four blocks share a root,
    // so only one atomic add is needed for each occupied neighbourhood.
    uint cells = countbits(Coverage[q]) + countbits(Coverage[q + uint2(1, 0)]) +
                 countbits(Coverage[q + uint2(0, 1)]) + countbits(Coverage[q + uint2(1, 1)]);
    if (!cells) {
        Groups[q] = 0u;
        return;
    }
    uint id = Components[ParentSlot(p)];
    [allow_uav_condition] while (true) {
        uint next = Components[ParentSlot(Position(id))];
        if (next == id) break;
        id = next;
    }
    InterlockedAdd(Components[CountSlot(Position(id))], cells);
    // Cache the first occupied block at the root. The next dispatch reads
    // only its own neighbourhood, so discarding coverage cannot race a lookup.
    uint2 root = 2u * Position(id);
    if (!Coverage[root]) {
        if (Coverage[root + uint2(1, 0)]) root.x++;
        else if (Coverage[root + uint2(0, 1)]) root.y++;
        else root += 1u;
    }
    // Every neighbourhood takes its part of the text's keys at once and hands it on to its blocks.
    uint total = 0u;
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        uint2 b = q + uint2(i & 1u, i >> 1u);
        if (all(b < Blocks)) total += Store[BlockAt(b) + BLOCK_PIXELS];
    }
    uint offset;
    InterlockedAdd(Store[BlockAt(root) + BLOCK_TOTAL], total, offset);
    [unroll] for (uint j = 0u; j < 4u; ++j) {
        uint2 b = q + uint2(j & 1u, j >> 1u);
        if (all(b < Blocks)) {
            Store[BlockAt(b) + BLOCK_OFFSET] = offset;
            offset += Store[BlockAt(b) + BLOCK_PIXELS];
        }
    }
    Groups[q] = 1u + root.x + (root.y << 16u);
}

// Work is the second list of sizes here: texts, chunks of keys, and behind both triples the number
// of keys so far.
void AddText(uint label, uint cells) {
    uint pixels = Store[RootAt(label) + BLOCK_TOTAL];
    uint chunks = (pixels + CHUNK_KEYS - 1u) / CHUNK_KEYS;
    uint text, start, first, old;
    Work.InterlockedAdd(0u, 1u, text);
    Work.InterlockedAdd(12u, chunks, first);
    Work.InterlockedAdd(24u, pixels, start);
    InterlockedMax(Table[STEP_FOUND], text + 1u, old);
    Store[RootAt(label) + BLOCK_TEXT] = text;
    uint at = TextAt(text);
    Store[at + TEXT_LABEL] = label;
    Store[at + TEXT_CELLS] = cells;
    Store[at + TEXT_START] = start;
    Store[at + TEXT_END] = start + pixels;
    Store[at + TEXT_CHUNK] = first;
    Store[at + TEXT_UNUSABLE] = 0u;
    Store[at + TEXT_BOX] = Store[at + TEXT_BOX + 1u] = 0xffffffffu;
    Store[at + TEXT_BOX + 2u] = Store[at + TEXT_BOX + 3u] = 0u;
    Store[at + TEXT_MOVE] = Store[at + TEXT_MOVE + 1u] = 0u;
    Store[at + TEXT_DIGIT] = 24u;
    Store[at + TEXT_KEYS] = Store[at + TEXT_KEYS + 1u] = 0u;
    Store[at + TEXT_RANKS] = (pixels - 1u) / 20u;
    Store[at + TEXT_RANKS + 1u] = (19u * pixels - 1u) / 20u;
    [loop] for (uint chunk = 0u; chunk < chunks; ++chunk) Store[ChunkAt(first + chunk)] = text;
}

// A block of a group that is too small: its ink stays part of the scene.
void Drop(uint2 block) {
    uint2 first = FirstPixel(4u * block), end = FirstPixel(4u * block + 4u);
    [loop] for (uint y = first.y; y < end.y; ++y) {
        [loop] for (uint column = first.x >> 5u; 32u * column < end.x; ++column) {
            uint old;
            InterlockedAnd(Store[LettersAt(column, y)], ~Span(first.x, end.x, column), old);
        }
    }
}

[numthreads(16, 16, 1)]
void filter_main(uint3 tid : SV_DispatchThreadID) {
    uint2 q = 2u * tid.xy;
    if (any(q >= Blocks)) return;
    uint packed = Groups[q];
    uint label = 0u;
    if (packed) {
        uint2 root = uint2((packed - 1u) & 65535u, (packed - 1u) >> 16u);
        uint cells = Components[CountSlot(root / 2u)];
        if (cells >= MinimumDepthCells) {
            label = 1u + root.y * Blocks.x + root.x;
            if (all(root / 2u == tid.xy)) AddText(label, cells);
        }
    }
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        uint2 p = q + uint2(i & 1u, i >> 1u);
        if (all(p < Blocks)) {
            Groups[p] = Coverage[p] ? label : 0u;
            if (!label && Coverage[p]) {
                Coverage[p] = 0u;
                Drop(p);
            }
        }
    }
}
