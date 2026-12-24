// Map raw DAV2 into the desired signed one-eye source-U candidate. The production entrypoint also
// updates requested model-input history and publishes the authenticated depth owner. Completion of
// the direct or indirect dispatch followed by UAV unbinding is the publication boundary; the tag
// written by thread zero is not a same-dispatch synchronization point. coordinate_main is a
// Dump-3D-only diagnostic entrypoint over the same authenticated source and has no history or owner
// side effects.

StructuredBuffer<float> InputBuffer : register(t0);
StructuredBuffer<float4> V2State : register(t1);
Texture2D<uint> TensorExclusion : register(t2);
StructuredBuffer<float4> MinMaxEma : register(t3);
StructuredBuffer<float> CurrentModelInput : register(t4);
StructuredBuffer<float4> DepthHealthState : register(t5);
RWTexture2D<float> Output : register(u0);
RWStructuredBuffer<float> PreviousModelInput : register(u1);
RWStructuredBuffer<uint> NearIdenticalHistoryOwnerOutput : register(u2);
// Only bound for the high-Pop Volume pass. All four channels belong to this dispatch.
RWTexture2D<float4> ReliefGuide : register(u3);

#include "include/depth_constants.hlsl"
#include "include/depth_analysis_domain.hlsl"
StructuredBuffer<TensorAnalysisDomain> TensorAnalysisDomainRead : register(t2);
#include "include/depth_analysis_domain_consumer.hlsl"
#include "include/depth_coordinate_v2.hlsl"
#include "include/sbs_adaptive_state_contract.generated.hlsl"
#include "include/depth_valid_history_contract.hlsl"
#define HOST_SBS_NEAR_IDENTICAL_CONSTANTS_REGISTER b2
#include "include/host_sbs_near_identical_constants.hlsl"
#include "include/host_sbs_near_identical_history_owner.hlsl"

static const uint NEAR_IDENTICAL_MAP_SKIP_INPUT_HISTORY = 1u << 3u;
static const uint NEAR_IDENTICAL_MAP_REMAP = 1u << 4u;

bool DepthHistoryAdvances() {
    return DepthValidHistoryAdvances(MinMaxEma[0].w);
}

void PublishNearIdenticalHistoryOwner(bool history_advances) {
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_CONTRACT_TAG] = 0u;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_CONTRACT_SCHEMA] =
        NEAR_IDENTICAL_HISTORY_OWNER_SCHEMA;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_FRAME_LOW] =
        near_identical_current_frame_low;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_FRAME_HIGH] =
        near_identical_current_frame_high;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_DOMAIN_TAG_LOW] =
        near_identical_domain_tag_low;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_DOMAIN_TAG_HIGH] =
        near_identical_domain_tag_high;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_TARGET_WIDTH] = target_w;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_TARGET_HEIGHT] = target_h;
    NearIdenticalHistoryOwnerOutput[
        NEAR_IDENTICAL_HISTORY_WORD_OBSERVATION_TIMESTAMP_LOW] =
            near_identical_observation_timestamp_low;
    NearIdenticalHistoryOwnerOutput[
        NEAR_IDENTICAL_HISTORY_WORD_OBSERVATION_TIMESTAMP_HIGH] =
            near_identical_observation_timestamp_high;

    bool owner_valid =
        history_advances &&
        asuint(SBS_STATE_CONTRACT_TAG_BITS(
            DepthHealthState[SBS_STATE_VECTOR_CONTRACT_TAG_BITS])) ==
            SBS_ADAPTIVE_STATE_CONTRACT_TAG &&
        (near_identical_current_frame_low != 0u ||
         near_identical_current_frame_high != 0u) &&
        (near_identical_domain_tag_low != 0u ||
         near_identical_domain_tag_high != 0u) &&
        (near_identical_observation_timestamp_low != 0u ||
         near_identical_observation_timestamp_high != 0u) &&
        DepthAnalysisContentValid() &&
        near_identical_stream_frame_delta == 0u &&
        NearIdenticalWorkValid(near_identical_expected_work) &&
        near_identical_expected_work_cookie ==
            (near_identical_expected_work == 0u ? 0u :
             near_identical_expected_work ^ NEAR_IDENTICAL_WORK_FLAGS_COOKIE);
    DeviceMemoryBarrier();
    if (owner_valid) {
        NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_CONTRACT_TAG] =
            NEAR_IDENTICAL_HISTORY_OWNER_TAG;
    }
}

// Measure continuity in requested parallax units, with bounded headroom at
// low Pop. Keep the curvature signal itself in canonical depth units.
float VolumeSlopeScale() {
    return clamp(V2VolumeReferenceGain() / 0.015f, 0.5f, 1.0f);
}

// Only the part above the default weight needs the wider spatial support.
float VolumeExtra() {
    return saturate(V2_VOLUME_WEIGHT - 1.0f);
}

// Both opposite chords cancel constant and linear depth ramps. Suppress an
// axis across depth discontinuities, irrespective of the object class.
float VolumeBend(uint2 offset, uint index, float center, float scale) {
    uint step = offset.x + offset.y * target_w;
    float4 samples = float4(InputBuffer[index - 2u * step], InputBuffer[index - step],
                            InputBuffer[index + step], InputBuffer[index + 2u * step]);
    float4 delta = (center - samples) * scale;
    if (any(isnan(delta)) || any(isinf(delta))) return 0.0f;
    float near_bend = (delta.y + delta.z) * 0.5f;
    float far_bend = (delta.x + delta.w) * 0.5f;
    float support = smoothstep(0.0f, 0.00001f, near_bend * far_bend);
    float4 change = abs(delta);
    float largest = max(max(change.x, change.y), max(change.z, change.w));
    // A quadratic has four times the bend at twice the radius. Subtracting
    // twice the inner response reduces amplification of fine depth ripples.
    // On a narrow peak the outer chord may already be flat on both ends.
    // Let its enhancement vanish instead of reversing the peak's curvature.
    float relief = sign(far_bend) * max(0.0f, abs(far_bend) - 2.0f * abs(near_bend));
    return support * relief *
           (1.0f - smoothstep(0.10f, lerp(0.24f, 0.20f, VolumeExtra()), largest * VolumeSlopeScale()));
}

// Evaluate the correction on a grid anchored to content. Each group loads
// a halo so adjacent groups evaluate the same kernel at their shared edge.
// Carry signed bend, guide depth and continuous surface support together.
// Support uses the full kernel mass, including missing and rejected samples.
// A 16-cell group spans at most four pitches. With 18 grid samples before
// the origin, 42 samples cover a radius of 19 pitches on both sides.
// Both arrays together occupy 29,232 bytes of the 32 KiB group budget.
static const uint volume_side = 42u;
groupshared float3 volume_grid[volume_side * volume_side];
groupshared float3 volume_rows[volume_side * 16];

uint VolumePitch(uint r) {
    return max(4u, (r + 5u) / 11u);
}

uint VolumeChord(uint r) {
    return max(1u, (7u * r + 5u) / 10u);
}

float3 VolumeSample(uint2 cell, uint4 rect, uint r) {
    if (any(cell < rect.xy) || any(cell >= rect.zw)) return 0.0f;
    uint2 margin = min(cell - rect.xy, rect.zw - 1u - cell);
    uint border = min(margin.x, margin.y);
    if (border <= 2u * r) return 0.0f;
    uint index = cell.y * target_w + cell.x;
    float raw = InputBuffer[index];
    if (!V2Finite(raw)) return 0.0f;
    float scale = V2_STATE_INVERSE_SCALE(V2State[0]);
    // The inset keeps both chord pairs inside the analysis rectangle.
    uint chord = VolumeChord(r);
    float bend = VolumeBend(uint2(chord, 0), index, raw, scale) +
                 VolumeBend(uint2(0, chord), index, raw, scale);
    // Bound each contribution before it can bleed into a nearby smooth patch.
    // Tighten this local bound over the last part of the gain range.
    // Small coherent responses still receive the full pad weight.
    float high = saturate((VolumeSlopeScale() - 0.80f) / 0.075f);
    float cap = 0.04f / (1.0f + high);
    bend = clamp(bend, -cap, cap);
    float weight = smoothstep(2.0f * r, 3.0f * r, (float)border);
    return float3(weight * bend, raw, 1.0f);
}

// Keep the sampling grid fixed when Pop changes. Only the kernel width varies.
float VolumeKernel(float d, float radius) {
    float u = d / radius;
    float w = saturate(1.0f - u * u);
    return w * w;
}

float VolumeWidth(uint r, uint pitch) {
    float chord = float(VolumeChord(r));
    float base = clamp(1.125f * chord, float(pitch), 14.0f * float(pitch));
    float wide = clamp(1.40f * chord, float(pitch), 19.0f * float(pitch));
    return lerp(base, wide, VolumeExtra());
}

// Filter signed corrections only. Excluded samples count as zero, so a
// silhouette attenuates nearby corrections rather than extending them.
float3 VolumeRow(uint x, uint row, int2 origin, uint4 rect, uint pitch, float width) {
    uint y = uint(origin.y + int(row * pitch));
    if (x < rect.x || x >= rect.z || y < rect.y || y >= rect.w) return 0.0f;
    float center = InputBuffer[y * target_w + x];
    if (!V2Finite(center)) return 0.0f;
    float scale = V2_STATE_INVERSE_SCALE(V2State[0]) * VolumeSlopeScale();
    float sum = 0.0f;
    float coverage = 0.0f;
    float norm = 0.0f;
    int offset = int(x) - origin.x;
    [unroll] for (int i = 0; i < int(volume_side); ++i) {
        float w = VolumeKernel(float(offset - i * int(pitch)), width);
        float3 v = volume_grid[row * volume_side + i];
        float falloff = 1.0f - smoothstep(0.05f, 0.16f, abs(center - v.y) * scale);
        sum += w * v.x * falloff;
        coverage += w * v.z * falloff;
        norm += w;
    }
    return float3(sum / max(norm, 1e-6f), center, coverage / max(norm, 1e-6f));
}

float VolumeDetail(uint2 cell, float center, float scale, uint step) {
    uint idx = cell.y * target_w + cell.x;
    float4 small = (center - float4(InputBuffer[idx - step], InputBuffer[idx + step],
                                    InputBuffer[idx - step * target_w], InputBuffer[idx + step * target_w])) * scale;
    float fine = 0.0f;
    if (all(isfinite(small))) {
        float4 a = abs(small);
        float peak = max(max(a.x, a.y), max(a.z, a.w));
        fine = dot(small, 0.25f) * (1.0f - smoothstep(0.03f, 0.10f, peak));
    }
    return fine;
}

float VolumeRelief(uint2 cell, uint4 rect, uint r, int2 origin, uint lane_x, float gain, out float2 support) {
    support = 0.0f;
    uint2 margin = min(cell - rect.xy, rect.zw - 1u - cell);
    uint border = min(margin.x, margin.y);
    if (border <= 2u * r) return 0.0f;

    uint pitch = VolumePitch(r);
    float width = VolumeWidth(r, pitch);
    float center = InputBuffer[cell.y * target_w + cell.x];
    float scale = V2_STATE_INVERSE_SCALE(V2State[0]);
    float guide_scale = scale * VolumeSlopeScale();
    float sum = 0.0f;
    float coverage = 0.0f;
    float norm = 0.0f;
    int offset = int(cell.y) - origin.y;
    [unroll] for (int j = 0; j < int(volume_side); ++j) {
        float w = VolumeKernel(float(offset - j * int(pitch)), width);
        float3 v = volume_rows[j * 16 + lane_x];
        float falloff = 1.0f - smoothstep(0.05f, 0.16f, abs(center - v.y) * guide_scale);
        sum += w * v.x * falloff;
        coverage += w * v.z * falloff;
        norm += w;
    }
    float extra = VolumeExtra();
    float interior = smoothstep(lerp(0.85f, 0.75f, extra), 1.0f, coverage / norm);
    float weight = smoothstep(2.0f * r, 3.0f * r, (float)border) * interior;
    // Blend two fixed footprints instead of rounding the radius as the pad moves.
    float fine = VolumeDetail(cell, center, scale, 1u);
    [branch] if (extra > 0.0f) {
        float wider = VolumeDetail(cell, center, scale, max(1u, r / 5u));
        fine = lerp(fine, wider, min(extra, 0.75f));
    }
    // A tilted surface already uses horizontal disparity. Taper the boost
    // with the cross-patch depth change, independent of the Closer offset.
    uint step = max(1u, (3u * VolumeChord(r) + 2u) / 5u);
    uint idx = cell.y * target_w + cell.x;
    float2 tilt = float2(InputBuffer[idx - step] - InputBuffer[idx + step],
                         InputBuffer[idx - step * target_w] - InputBuffer[idx + step * target_w]);
    if (!all(isfinite(tilt))) return 0.0f;
    float projected_tilt = length(tilt) * guide_scale;
    float headroom = 1.0f - smoothstep(0.0f, 0.126f, projected_tilt);
    float bend = 2.47f * sum / norm;
    // Keep the detail suppression independent of the slope taper and
    // retain the existing onset, final support and per-eye bound.
    float damping = lerp(0.65f, 1.36f, extra);
    float onset = lerp(0.0005f, 0.00005f, extra);
    float boosted = gain * ((1.0f + extra) * bend * headroom - damping * fine * smoothstep(0.0f, onset, abs(bend)));
    // Give distant surfaces a smaller correction without excluding them.
    // Use the camera coordinate before Closer so moving the zero plane never
    // reclassifies a surface or changes the shape of the scene.
    float coordinate = (center - V2_STATE_CENTER(V2State[0])) * scale;
    boosted *= lerp(0.5f, 1.0f, smoothstep(-0.65f, -0.20f, coordinate));
    support = float2(weight * min(1.0f, V2_VOLUME_WEIGHT), headroom);
    float limit = V2VolumeLimit();
    return support.x * clamp(boosted, -limit, limit);
}

bool CanonicalCoordinate(uint index, out float coordinate) {
    coordinate = 0.0f;
    float4 mapping_state = V2State[2];
    if (asuint(V2_STATE_RENDERER_AUTHORIZATION_BITS(mapping_state)) != V2_CONTRACT_TAG ||
        !V2JointPlaneConstantsValid() ||
        asuint(V2_STATE_JOINT_PLANE_MODE_BITS(mapping_state)) != v2_joint_plane_mode) {
        return false;
    }
    float4 active = V2State[0];
    // State resolve has already authenticated the current scene camera and made current-frame
    // validity atomic with it. The versioned authorization token above is the only state guard
    // needed in this per-texel pass.
    float raw = InputBuffer[index];
    if (!V2Finite(raw)) {
        return false;
    }
    coordinate = (raw - V2_STATE_CENTER(active)) * V2_STATE_INVERSE_SCALE(active);
    if (!V2Finite(coordinate)) {
        coordinate = 0.0f;
        return false;
    }
    return true;
}

void MapDepth(uint3 id, bool use_domain, bool compact_requested) {
    uint4 domain_rectangle = 0u;
    bool domain_valid = true;
    if (use_domain) domain_valid = LoadTensorAnalysisDomain(domain_rectangle);
    bool history_advances = DepthHistoryAdvances() && (!use_domain || domain_valid);
    bool remap = near_identical_request_flags == NEAR_IDENTICAL_MAP_REMAP;
    bool skip_input_history = remap || near_identical_request_flags == NEAR_IDENTICAL_MAP_SKIP_INPUT_HISTORY;

    // Eligible comparison inputs retain the edge-replicated padding supplied by preprocessing.
    // The map-specific request flag leaves the authenticated depth owner independent of the copy.
    if (!skip_input_history &&
        id.x < target_w && id.y < target_h && history_advances) {
        uint plane = target_w * target_h;
        uint raw_index = id.y * target_w + id.x;
        PreviousModelInput[raw_index] = CurrentModelInput[raw_index];
        PreviousModelInput[raw_index + plane] = CurrentModelInput[raw_index + plane];
        PreviousModelInput[raw_index + 2u * plane] = CurrentModelInput[raw_index + 2u * plane];
    }

    if (!remap && all(id == uint3(0u, 0u, 0u))) {
        PublishNearIdenticalHistoryOwner(history_advances);
    }

    // The compact dispatch starts at zero as usual. Translate only after publishing the owner
    // from the physical origin. Use b0 even when the structured domain fails authentication so
    // every admitted destination still receives this dispatch's invalid-data zero.
    bool compact = compact_requested && DepthAnalysisContentValid();
    bool compact_dispatch = compact && skip_input_history;
    // All lanes must reach the barrier, including a partial or compact last group.
    uint2 extent = domain_rectangle.zw - domain_rectangle.xy;
    uint r = max(1u, (min(extent.x, extent.y) + 10u) / 20u);
    int2 origin = 0;
    bool volume = V2_VOLUME_ENABLED == 1u && V2_VOLUME_WEIGHT > 0.0f && use_domain;
    [branch] if (volume) {
        uint pitch = VolumePitch(r);
        uint2 base = (id.xy & ~15u) + uint2(compact_dispatch ? analysis_content_left : 0u, 0u);
        int2 grid = int2((max(base, domain_rectangle.xy) - domain_rectangle.xy) / pitch);
        origin = int2(domain_rectangle.xy) + (grid - 18) * int(pitch);
        uint2 lane = id.xy & 15u;
        [loop] for (uint idx = lane.y * 16u + lane.x; idx < volume_side * volume_side; idx += 256u) {
            uint2 sample_cell = uint2(origin + int2(uint2(idx % volume_side, idx / volume_side) * pitch));
            volume_grid[idx] = domain_valid ? VolumeSample(sample_cell, domain_rectangle, r) : 0.0f;
        }
        GroupMemoryBarrierWithGroupSync();
        [loop] for (uint row = lane.y; row < volume_side; row += 16u) {
            volume_rows[row * 16u + lane.x] = VolumeRow(base.x + lane.x, row, origin,
                domain_rectangle, pitch, VolumeWidth(r, pitch));
        }
        GroupMemoryBarrierWithGroupSync();
    }
    uint map_width = compact_dispatch ? analysis_content_right - analysis_content_left : target_w;
    if (id.x >= map_width || id.y >= target_h) {
        return;
    }
    uint2 position = uint2(id.x + (compact_dispatch ? analysis_content_left : 0u), id.y);
    if (compact && !compact_dispatch &&
        (position.x < analysis_content_left || position.x >= analysis_content_right)) {
        return;
    }
    bool guide = V2_VOLUME_ENABLED == 1u && V2_VOLUME_WEIGHT > 1.0f;
    if (guide) ReliefGuide[position] = 0.0f;
    // Synthetic letterbox cells are a nearest-boundary extension of the real analysis domain.
    // Sanitizing before ownership and both limiters prevents arbitrary model padding output from
    // entering a valid row/column envelope.
    if (use_domain && !domain_valid) {
        Output[position] = 0.0f;
        return;
    }
    uint2 sample_position = !TensorAnalysisCellAdmitted(position, use_domain, domain_valid, domain_rectangle) ?
        TensorAnalysisClampCell(position, use_domain, domain_rectangle) : position;
    uint index = sample_position.y * target_w + sample_position.x;
    float coordinate;
    if (!CanonicalCoordinate(index, coordinate)) {
        Output[position] = 0.0f;
        return;
    }
    float4 active = V2State[0];
    float requested = v2_requested_gain *
        (coordinate - V2_STATE_CONVERGENCE_CURVE(active) + V2_ZERO_ADJUSTMENT);
    if (V2_INDEPENDENT_PAD) {
        requested = v2_requested_gain * (coordinate - V2_STATE_CONVERGENCE_CURVE(active))
                  + V2VolumeReferenceGain() * V2_ZERO_ADJUSTMENT;
    }
    // Only a validated rectangular input can authorize the complete sample footprint.
    [branch] if (volume && domain_valid) {
        float2 support;
        float correction = VolumeRelief(sample_position, domain_rectangle, r, origin, id.x & 15u, V2VolumeReferenceGain(), support);
        if (guide) ReliefGuide[position] = float4(requested, coordinate, support);
        // Relief sees a fixed camera. The guide retains the real two-axis placement.
        if (guide && V2_INDEPENDENT_PAD) requested = V2VolumeReferenceGain() * coordinate;
        requested += correction;
    }
    // Only the independent relief pass consumes this scratch field. Clipping the
    // reference here would turn the difference to the unclipped guide into bend.
    // The actual display request is always bounded, including relief fallbacks.
    bool reference_only = guide && V2_INDEPENDENT_PAD && volume && domain_valid;
    float candidate = reference_only ? requested : V2BoundDisplayParallax(requested);
    if (!V2Finite(candidate)) {
        candidate = 0.0f;
    }
    Output[position] = candidate;
}

void MapCoordinate(uint3 id, bool use_domain) {
    uint4 domain_rectangle = 0u;
    bool domain_valid = true;
    if (use_domain) domain_valid = LoadTensorAnalysisDomain(domain_rectangle);
    if (id.x >= target_w || id.y >= target_h) {
        return;
    }
    float coordinate;
    if (use_domain && !domain_valid) {
        Output[id.xy] = 0.0f;
        return;
    }
    uint2 sample_position = !TensorAnalysisCellAdmitted(id.xy, use_domain, domain_valid, domain_rectangle) ?
        TensorAnalysisClampCell(id.xy, use_domain, domain_rectangle) : id.xy;
    CanonicalCoordinate(sample_position.y * target_w + sample_position.x, coordinate);
    Output[id.xy] = coordinate;
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) { MapDepth(id, false, false); }

[numthreads(16, 16, 1)]
void domain_main(uint3 id : SV_DispatchThreadID) { MapDepth(id, true, false); }

[numthreads(16, 16, 1)]
void compact_domain_main(uint3 id : SV_DispatchThreadID) { MapDepth(id, true, true); }

[numthreads(16, 16, 1)]
void coordinate_main(uint3 id : SV_DispatchThreadID) { MapCoordinate(id, false); }

[numthreads(16, 16, 1)]
void domain_coordinate_main(uint3 id : SV_DispatchThreadID) { MapCoordinate(id, true); }
