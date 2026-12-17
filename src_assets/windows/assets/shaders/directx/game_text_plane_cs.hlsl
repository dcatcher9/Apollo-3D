// SPDX-License-Identifier: GPL-3.0-only
// One rigid dialogue plane. Select the nearest-rank P95 of signed FP32 keys.
// Only compacted ink samples enter this dispatch. Plane[0] changes from count
// to the selected float bits, or stays zero when no ink was confirmed.
RWBuffer<uint> Keys : register(u0);
RWBuffer<uint> Plane : register(u1);
groupshared uint bins[256], prefix, rank, total;

[numthreads(256, 1, 1)]
void main_cs(uint lane : SV_GroupIndex) {
    if (!lane) {
        total = Plane[0];
        prefix = 0u;
        rank = total ? total - 1u - total / 20u : 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint passIndex = 0; passIndex < 4; ++passIndex) {
        uint shift = 24u - passIndex * 8u;
        uint mask = ~(0xffffffffu >> (24u - shift));
        bins[lane] = 0u;
        GroupMemoryBarrierWithGroupSync();
        for (uint i = lane; i < total; i += 256u) {
            uint key = Keys[i];
            if ((key & mask) == prefix) InterlockedAdd(bins[(key >> shift) & 255u], 1u);
        }
        GroupMemoryBarrierWithGroupSync();
        if (!lane) {
            [loop] for (uint b = 0u; b < 256u; ++b) {
                if (rank < bins[b]) {
                    prefix |= b << shift;
                    break;
                }
                rank -= bins[b];
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (!lane && total)
        Plane[0] = prefix ^ ((prefix >> 31u) ? 0x80000000u : 0xffffffffu);
}
