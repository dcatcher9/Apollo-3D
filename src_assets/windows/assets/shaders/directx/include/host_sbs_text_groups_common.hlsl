#ifndef HOST_SBS_TEXT_GROUPS_COMMON_HLSL
#define HOST_SBS_TEXT_GROUPS_COMMON_HLSL

// Spatial text groups for one completed native matte. No depth or previous frame.
// A group describes *only* the ink in its cells. Whitespace is never protected.
//
// Shared by host_sbs_text_groups_cs.hlsl and host_sbs_group_planes_cs.hlsl: the bindings (u0-u2,
// b0) and the seed, link, flatten and filter passes. Both shaders compile these entry points
// under the same names, so the entry points themselves are here.
//
// The includer declares first:
//   uint Marked(uint2 pixel);  whether a source pixel is ink
//   bool ActiveRow(uint y);    whether a source row can hold ink
// and, when it defines HOST_GROUP_DRAW to also count and reserve each group's samples:
//   RWBuffer<uint> Stats, RWBuffer<uint> Samples, and void ReserveGroup(uint label, uint count).

globallycoherent RWTexture2D<uint> Components : register(u0);
RWTexture2D<uint> Groups : register(u1);
RWTexture2D<uint> Coverage : register(u2);
cbuffer Layout : register(b0) {
    uint2 Picture;
    uint2 Blocks;
    uint2 Origin;
    uint2 Extent;
    uint MinimumDepthCells;
    uint Capacity;
    float2 Slopes;
    uint ExportDense;
};

#ifdef HOST_GROUP_DRAW
uint BlockLabel(uint2 p) { return 1u + p.x + p.y * Blocks.x; }
void StorePixelCount(uint2 p, uint pixels) {
    uint at = 4u * BlockLabel(p);
    Stats[at] = pixels;
    Stats[at + 1u] = 0u;
}
#endif

// Only connectivity uses 2x2 neighbourhoods of 4x4 blocks. Keeping these
// neighbours together lets short strokes support the same gap estimate.
// The low 24 bits uniquely name a neighbourhood in the live depth field.
// Reversed bits of an odd-stride diagonal index break long serial
// parent chains along solid rows and columns.
uint Number(uint2 p) { return (reversebits(p.x + 13u * p.y) & 0xff000000u) | ((p.y << 12u) + p.x + 1u); }
uint2 Position(uint id) { return uint2((id - 1u) & 4095u, ((id - 1u) >> 12u) & 4095u); }

// Two consecutive words per neighbourhood. Both seed paths reset counts
// in the same dispatch that assigns parents, including on an empty frame.
uint2 ParentSlot(uint2 p) { return uint2(2u * p.x, p.y); }
uint2 CountSlot(uint2 p) { return ParentSlot(p) + uint2(1, 0); }
void ResetComponent(uint2 p) {
    Components[ParentSlot(p)] = Number(p);
    Components[CountSlot(p)] = 0u;
}

// Inverse of the pixel-centre lookup used for group membership. Each
// source pixel belongs to precisely one block, even at a half-cell tie.
// Clamping here leaves padded depth cells and empty intervals untouched.
uint2 FirstPixel(uint2 edge) {
    uint2 relative = min(max(edge, Origin) - Origin, Extent);
    return (2u * relative * Picture + Extent - 1u) / (2u * Extent);
}

// Smaller inputs: one lane gathers the source footprint of a whole block.
// Compare to the three internal edges instead of dividing per marked pixel.
[numthreads(16, 16, 1)]
void seed_main(uint3 tid : SV_DispatchThreadID) {
    uint2 p = tid.xy;
    if (any(p >= Blocks)) return;
    uint2 d = p * 4u;
    uint2 first = FirstPixel(d), end = FirstPixel(d + 4u);
    uint2 e1 = FirstPixel(d + 1u), e2 = FirstPixel(d + 2u), e3 = FirstPixel(d + 3u);
    uint bits = 0u, pixels = 0u;
    [loop] for (uint y = first.y; y < end.y; ++y) {
        if (!ActiveRow(y)) continue;
        uint row = uint(y >= e1.y) + uint(y >= e2.y) + uint(y >= e3.y);
        [loop] for (uint x = first.x; x < end.x; ++x) {
            uint col = uint(x >= e1.x) + uint(x >= e2.x) + uint(x >= e3.x);
            if (Marked(uint2(x, y))) {
                bits |= 1u << (4u * row + col);
                ++pixels;
            }
        }
    }
    Coverage[p] = bits;
#ifdef HOST_GROUP_DRAW
    StorePixelCount(p, pixels);
#endif
    if (all((p & 1u) == 0u)) ResetComponent(p / 2u);
}

// Larger footprints: one lane per depth texel. Reduce 16 independent
// 4x4 masks in shared memory. Padded lanes participate in both barriers.
groupshared uint masks[16], pixelCounts[16];
[numthreads(16, 16, 1)]
void seed_large_main(uint3 tid : SV_DispatchThreadID, uint3 local : SV_GroupThreadID, uint index : SV_GroupIndex) {
    uint2 d = tid.xy;
    if (index < 16u) masks[index] = pixelCounts[index] = 0u;
    if (all((d & 7u) == 0u) && all(d / 4u < Blocks)) ResetComponent(d / 8u);
    uint2 first = FirstPixel(d), end = FirstPixel(d + 1u);
    uint pixels = 0u;
    [loop] for (uint y = first.y; y < end.y; ++y) {
        if (!ActiveRow(y)) continue;
        [loop] for (uint x = first.x; x < end.x; ++x) pixels += uint(Marked(uint2(x, y)) != 0u);
    }
    GroupMemoryBarrierWithGroupSync();
    uint slot = (local.y / 4u) * 4u + local.x / 4u;
    if (pixels) {
        InterlockedOr(masks[slot], 1u << ((d.y & 3u) * 4u + (d.x & 3u)));
#ifdef HOST_GROUP_DRAW
        InterlockedAdd(pixelCounts[slot], pixels);
#endif
    }
    GroupMemoryBarrierWithGroupSync();
    if (all((d & 3u) == 0u) && all(d / 4u < Blocks)) {
        Coverage[d / 4u] = masks[slot];
#ifdef HOST_GROUP_DRAW
        StorePixelCount(d / 4u, pixelCounts[slot]);
#endif
    }
}

// Coverage is immutable during linking and counting. Out-of-bounds reads return zero.
bool IsInk(int2 p) {
    int2 q = 2 * p;
    return (Coverage[q] | Coverage[q + int2(1, 0)] | Coverage[q + int2(0, 1)] | Coverage[q + int2(1, 1)]) != 0u;
}

// Hook the larger number to the smaller. A competing hook may have won, in
// which case join its old subtree too. The larger number strictly decreases
// on every retry. There is no wait for a different thread or thread group.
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

// Estimate glyph height near a gap. A narrow stroke's neighbour supplies
// support for a baseline or dot. Cap the search so a tall bar or a stack
// of lines cannot connect unrelated regions across the screen.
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
        // Short gaps reconnect accents, detached strokes and underlines.
        // Larger gaps require local text of a corresponding size. Across
        // rows require actual overlap in x and a smaller gap than along a line.
        bool link = d <= 2u;
        if (!link) {
            uint a = HeightAt(p), b = HeightAt(q);
            // A detached dot or dash carries no useful font size of its own.
            uint heights = min(a, b) <= 2u ? 2u * max(a, b) : a + b;
            // Round allowed gaps to the nearest whole cell.
            link = along ? (d - 1u) * 10u <= 9u * heights + 5u :
                           (d - 1u) * 5u <= heights + 2u;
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
        Bridge(p, int2(0, 1), 7u, false);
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
#ifdef HOST_GROUP_DRAW
    uint total = 0u;
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        uint2 b = q + uint2(i & 1u, i >> 1u);
        if (all(b < Blocks)) total += Stats[4u * BlockLabel(b)];
    }
    // One allocation per occupied neighbourhood. Keep each block's
    // relative offset past the sample arena until collect consumes it.
    uint offset;
    InterlockedAdd(Stats[4u * BlockLabel(root) + 1u], total, offset);
    [unroll] for (uint j = 0u; j < 4u; ++j) {
        uint2 b = q + uint2(j & 1u, j >> 1u);
        if (all(b < Blocks)) {
            uint block = BlockLabel(b);
            Samples[Capacity + Picture.x * Picture.y + block - 1u] = offset;
            offset += Stats[4u * block];
        }
    }
#endif
    Groups[q] = 1u + root.x + (root.y << 16u);
}

[numthreads(16, 16, 1)]
void filter_main(uint3 tid : SV_DispatchThreadID) {
    uint2 q = 2u * tid.xy;
    if (any(q >= Blocks)) return;
    uint packed = Groups[q];
    uint label = 0u;
    if (packed) {
        uint2 root = uint2((packed - 1u) & 65535u, (packed - 1u) >> 16u);
        uint n = Components[CountSlot(root / 2u)];
        if (n >= MinimumDepthCells) {
            label = 1u + root.y * Blocks.x + root.x;
#ifdef HOST_GROUP_DRAW
            if (all(root / 2u == tid.xy)) ReserveGroup(label, Stats[4u * label + 1u]);
#endif
        }
    }
    [unroll] for (uint i = 0u; i < 4u; ++i) {
        uint2 p = q + uint2(i & 1u, i >> 1u);
        if (all(p < Blocks)) {
            Groups[p] = Coverage[p] ? label : 0u;
            if (packed && !label) Coverage[p] = 0u;
        }
    }
}

#endif
