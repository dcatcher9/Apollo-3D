// Frame-local text targets on the ordinary scene grid. The draw itself
// keeps the standard per-eye inverse, including the ROI and P010 routes.
#include "include/sbs_reprojection_v2_common.hlsl"
#include "include/host_sbs_shared_text_matte.hlsl"

RWBuffer<uint> Stats : register(u3);
RWByteAddressBuffer Work : register(u4);
RWBuffer<uint> Samples : register(u5);
RWTexture2D<float> Result : register(u6);

bool ActiveRow(uint y);

// Revalidate the completed observation against the current RGB before
// grouping. A reused depth estimate does not authorize stale glyphs.
uint Marked(uint2 p) {
    // The common contributor maps the full source coordinate to either
    // a network matte or the helper's cropped rows (TextIdentity[10]).
    uint valid = TextMatteContributor(int2(p + subtitle_render_source.xy)) ? 1u : 0u;
    // The first eye is unused until field_main. Cache exact membership
    // here so collect and both eyes see the same RGB validation.
    Result[p] = float(valid);
    return valid;
}

void ReserveGroup(uint label, uint count);

// The seed, flatten and filter entry points of this shader are in the shared header.
#define HOST_GROUP_DRAW 1
#include "include/host_sbs_text_groups_common.hlsl"

// The tail of Samples is also a read-only row view for the inverse.
// Never consult cached pixels outside these rows, including after a crop change.
uint RowIndex(uint y) { return Capacity + Picture.x * Picture.y + Blocks.x * Blocks.y + y; }
bool ActiveRow(uint y) { return y < Picture.y && Samples[RowIndex(y)] != 0u; }

groupshared uint rowInk;
[numthreads(256, 1, 1)]
void rows_main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint y = group.x;
    uint local = y - TextIdentity[10u];
    if (!lane) rowInk = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint ink = 0u;
    if (local < TextIdentity[11u]) {
        for (uint x = lane; x < Picture.x; x += 256u)
            ink |= TextMatte.Load(int3(x, local, 0));
    }
    if (ink) InterlockedOr(rowInk, 1u);
    GroupMemoryBarrierWithGroupSync();
    if (!lane) {
        Samples[RowIndex(y)] = rowInk;
        // Each entry is a DispatchIndirect triple. Empty frames leave X zero.
        if (rowInk) {
            Work.InterlockedOr(0u, (Blocks.x + 3u) / 4u);
            Work.InterlockedOr(12u, (Blocks.x + 31u) / 32u);
            Work.InterlockedOr(24u, (Blocks.x + 15u) / 16u);
            Work.InterlockedOr(36u, Picture.y);
        }
    }
}

// The two dispatch sizes are the number of labels and the total
// number of chunks. Even one large subtitle uses many independent SMs.
#define CHUNK_SIZE 4096u
uint StateAt(uint slot) { return RowIndex(Picture.y) + 5u * slot; }
uint ChunkAt(uint chunk) { return StateAt(Capacity) + 513u * chunk; }
uint ChunksFor(uint n) { return (n + CHUNK_SIZE - 1u) / CHUNK_SIZE; }

void ReserveGroup(uint label, uint count) {
    uint slot, start, first;
    Work.InterlockedAdd(0u, 1u, slot);
    Work.InterlockedAdd(12u, count, start);
    Work.InterlockedAdd(16u, ChunksFor(count), first);
    Samples[slot] = label;
    uint at = 4u * label;
    Stats[at] = start;
    Stats[at + 1u] = start + count;
    Stats[at + 2u] = first;
    Stats[at + 3u] = 0u;
    uint state = StateAt(slot);
    Samples[state] = 24u;
    Samples[state + 1u] = Samples[state + 2u] = 0u;
    Samples[state + 3u] = (count - 1u) / 20u;
    Samples[state + 4u] = (19u * count - 1u) / 20u;
    for (uint k = 0u; k < ChunksFor(count); ++k) Samples[ChunkAt(first + k)] = slot;
}

// Map finite signed floats to unsigned keys in increasing numerical order.
uint OrderedKey(float v) {
    uint b = asuint(v);
    return b ^ ((b >> 31u) ? 0xffffffffu : 0x80000000u);
}
float FromKey(uint k) {
    return asfloat(k ^ ((k >> 31u) ? 0x80000000u : 0xffffffffu));
}

// Pixel centres in the source map to the authenticated content rectangle.
float2 DepthPosition(uint2 pixel) {
    return float2(Origin) + (float2(pixel) + 0.5f) * (float2(Extent) / float2(Picture));
}

// The statistics use full-precision interpolation so quantile ranks
// do not depend on the hardware sampler's fractional-coordinate bits.
float PixelParallax(uint2 pixel) {
    uint w, h;
    BaseParallax.GetDimensions(w, h);
    float2 p = clamp(DepthPosition(pixel) - 0.5f, 0.0f, float2(w - 1, h - 1));
    uint2 a = uint2(p), b = min(a + 1u, uint2(w, h) - 1u);
    float2 f = frac(p);
    return lerp(lerp(BaseParallax[a], BaseParallax[uint2(b.x, a.y)], f.x),
                lerp(BaseParallax[uint2(a.x, b.y)], BaseParallax[b], f.x), f.y);
}

[numthreads(16, 16, 1)]
void collect_main(uint3 tid : SV_DispatchThreadID) {
    uint2 block = tid.xy;
    if (any(block >= Blocks)) return;
    uint label = Groups[block];
    if (!label) return;
    uint at = 4u * label;
    uint offset = Samples[Capacity + Picture.x * Picture.y + BlockLabel(block) - 1u];
    uint index = Capacity + Stats[at] + offset;
    uint2 first = FirstPixel(block * 4u), end = FirstPixel(block * 4u + 4u);
    bool invalid = false;
    [loop] for (uint y = first.y; y < end.y; ++y) {
        if (!ActiveRow(y)) continue;
        [loop] for (uint x = first.x; x < end.x; ++x) {
            uint2 p = uint2(x, y);
            if (!Result[p]) continue;
            float q = PixelParallax(p);
            uint key = isfinite(q) && abs(q) <= V2_DIRECT_CONTAINER_LIMIT ? OrderedKey(q) : 0xffffffffu;
            invalid = invalid || key == 0xffffffffu;
            Samples[index++] = key;
        }
    }
    if (invalid) InterlockedOr(Stats[at + 3u], 1u);
}

// Select both exact signed FP32 ranks from most to least significant byte.
// Eight copies with an odd stride spread updates to popular bins across banks.
groupshared uint histogram[8 * 513];
groupshared uint partial[32], prefix[2], nextRank[2];

[numthreads(512, 1, 1)]
void histogram_main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint chunk = ChunkAt(group.x), slot = Samples[chunk];
    uint at = 4u * Samples[slot], state = StateAt(slot);
    uint first = Stats[at] + (group.x - Stats[at + 2u]) * CHUNK_SIZE;
    uint end = min(first + CHUNK_SIZE, Stats[at + 1u]);
    uint shift = Samples[state], mask = ~(0xffffffffu >> (24u - shift));
    uint a = Samples[state + 1u], b = Samples[state + 2u];
    [unroll] for (uint h = 0; h < 8; ++h) histogram[513u * h + lane] = 0u;
    GroupMemoryBarrierWithGroupSync();
    for (uint i = first + lane; i < end; i += 512u) {
        uint key = Samples[Capacity + i];
        uint bin = ((key >> shift) & 255u) + (lane & 7u) * 513u;
        if ((key & mask) == a) InterlockedAdd(histogram[bin], 1u);
        if (a != b && (key & mask) == b) InterlockedAdd(histogram[256u + bin], 1u);
    }
    GroupMemoryBarrierWithGroupSync();
    uint sum = 0u;
    [unroll] for (uint k = 0; k < 8; ++k) sum += histogram[k * 513u + lane];
    Samples[chunk + 1u + lane] = sum;
}

[numthreads(512, 1, 1)]
void quantiles_main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint at = 4u * Samples[group.x], state = StateAt(group.x);
    uint shift = Samples[state];
    uint a = Samples[state + 1u], b = Samples[state + 2u];
    uint which = lane >> 8u;
    uint rank = Samples[state + 3u + which];
    uint first = Stats[at + 2u], n = ChunksFor(Stats[at + 1u] - Stats[at]);
    uint bin = a == b ? lane & 255u : lane;
    uint sum = 0u;
    for (uint i = 0u; i < n; ++i) sum += Samples[ChunkAt(first + i) + 1u + bin];
    uint own = sum;
    histogram[lane] = sum;
    GroupMemoryBarrierWithGroupSync();
    uint bucket = lane & 255u;
    // Sum 16-bin chunks in parallel. Each lane then reads the
    // preceding chunk totals and its own partial chunk, without a
    // barrier at every bit of the scan.
    uint base = lane & ~15u;
    [unroll] for (uint j = 0; j < 15u; ++j) {
        if (j < (lane & 15u)) sum += histogram[base + j];
    }
    if ((lane & 15u) == 15u) partial[lane >> 4u] = sum;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint t = 0; t < 15u; ++t) {
        if (t < (bucket >> 4u)) sum += partial[(lane >> 8u) * 16u + t];
    }
    uint prior = sum - own;
    if (prior <= rank && rank < sum) {
        prefix[which] = (which ? b : a) | (bucket << shift);
        nextRank[which] = rank - prior;
    }
    AllMemoryBarrierWithGroupSync();
    if (shift) {
        if (!lane) Samples[state] = shift - 8u;
        if (lane < 2u) {
            Samples[state + 1u + lane] = prefix[lane];
            Samples[state + 3u + lane] = nextRank[lane];
        }
    } else if (!lane) {
        if (Stats[at + 3u]) {
            Stats[at + 2u] = Stats[at + 3u] = 0u;
            return;
        }
        uint2 source;
        bool valid = SubtitleRenderAuthorized(source) &&
            all(Picture == subtitle_render_source.zw) &&
            all(Origin == uint2(TextIdentity[16u], TextIdentity[17u])) &&
            all(Origin + Extent == uint2(TextIdentity[18u], TextIdentity[19u]));
        float low = FromKey(prefix[0]), high = FromKey(prefix[1]);
        float d = (high - low) * float(Picture.x);
        Stats[at + 2u] = asuint(high);
        Stats[at + 3u] = asuint(valid ? d * d / (1.0f + d * d) : 0.0f);
    }
}

// One group owns both eyes of a native source row. Read the cached
// membership before replacing it with the ordinary slope-limited field.
#define LANES 512
#define PER_LANE 10
groupshared float4 border[LANES];


float2 ReadSceneEyes(uint2 pixel, uint2 size, bool stereo) {
    float2 uv = DepthPosition(pixel) / float2(size);
    float2 value = 0.0f;
    if (stereo) {
        uv.y = 0.5f * clamp(uv.y, 0.5f / size.y, 1.0f - 0.5f / size.y);
        value.x = EyeParallax.SampleLevel(LinearSampler, uv, 0);
        value.y = EyeParallax.SampleLevel(LinearSampler, uv + float2(0, 0.5f), 0);
    } else {
        value = BaseParallax.SampleLevel(LinearSampler, uv, 0).xx;
    }
    return value;
}

[numthreads(LANES, 1, 1)]
void field_main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint2 size, eyes;
    BaseParallax.GetDimensions(size.x, size.y);
    EyeParallax.GetDimensions(eyes.x, eyes.y);
    bool stereo = eyes.y == size.y * 2u;
    uint y = group.x;
    uint span = (Picture.x + LANES - 1u) / LANES;
    uint first = span * lane;
    float2 step = Slopes / float(Picture.x);
    // Bilinear interpolation at the edge of an active row needs one neighbour.
    if (!lane) rowInk = ActiveRow(y) ? 2u : uint(ExportDense || ActiveRow(y - 1u) || ActiveRow(y + 1u));
    GroupMemoryBarrierWithGroupSync();
    if (!rowInk) return;
    uint bits = 0u;
    if (rowInk == 1u) {
        for (uint x = lane; x < Picture.x; x += LANES) {
            float2 q = ReadSceneEyes(uint2(x, y), size, stereo);
            Result[uint2(x, y)] = q.x;
            Result[uint2(x, y + Picture.y)] = q.y;
        }
        return;
    }
    // Each lane reads and then replaces only its own pixels.
    for (uint x = first; x < min(first + span, Picture.x); ++x) {
        if (Result[uint2(x, y)] != 0.0f) bits |= 1u << (x - first);
    }
    float2 v[PER_LANE];
    float4 carry = -1.0f;
    [unroll] for (uint i = 0u; i < PER_LANE; ++i) {
        float2 q = -1.0f;
        if (i < span && first + i < Picture.x) {
            uint2 p = uint2(first + i, y);
            q = ReadSceneEyes(p, size, stereo);
            [branch] if (bits & (1u << i)) {
                uint2 cell = Origin + ((2u * p + 1u) * Extent) / (2u * Picture);
                uint label = Groups[cell / 4u];
                if (label) {
                    float target = asfloat(Stats[4u * label + 2u]);
                    float weight = asfloat(Stats[4u * label + 3u]);
                    q = lerp(q, target.xx, weight);
                }
            }
        }
        v[i] = q;
        if (i < span) {
            carry.xy = max(q, carry.xy - step);
            carry.zw = max(carry.zw, q - float(i) * step.yx);
        }
    }
    border[lane] = carry;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s = 1u; s < LANES; s *= 2u) {
        if (lane >= s) carry.xy = max(carry.xy, border[lane - s].xy - float(s * span) * step);
        if (lane + s < LANES) carry.zw = max(carry.zw, border[lane + s].zw - float(s * span) * step.yx);
        GroupMemoryBarrierWithGroupSync();
        border[lane] = carry;
        GroupMemoryBarrierWithGroupSync();
    }
    float2 left = lane == 0u ? -1.0f : border[lane - 1u].xy;
    float2 right = lane == LANES - 1u ? -1.0f : border[lane + 1u].zw;
    [unroll] for (uint k = 0u; k < PER_LANE; ++k) {
        left = max(v[k], left - step);
        v[k] = left;
    }
    [unroll] for (int t = PER_LANE - 1; t >= 0; --t) {
        if (uint(t) < span && first + t < Picture.x) {
            right = max(v[t], right - step.yx);
            Result[uint2(first + t, y)] = right.x;
            Result[uint2(first + t, y + Picture.y)] = right.y;
        }
    }
}
