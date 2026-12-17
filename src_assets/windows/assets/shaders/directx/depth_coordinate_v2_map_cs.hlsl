// Map raw DAV2 into the desired signed one-eye source-U candidate. The production entrypoint also
// updates requested model-input history and publishes the authenticated depth owner. Completion of
// the direct or indirect dispatch followed by UAV unbinding is the publication boundary; the tag
// written by thread zero is not a same-dispatch synchronization point. coordinate_main is a
// Dump-3D-only diagnostic entrypoint over the same authenticated source and has no history or owner
// side effects.

StructuredBuffer<float> InputBuffer : register(t0);
StructuredBuffer<float4> ShadowState : register(t1);
Texture2D<uint> TensorExclusion : register(t2);
StructuredBuffer<float4> MinMaxEma : register(t3);
StructuredBuffer<float> CurrentModelInput : register(t4);
StructuredBuffer<float4> DepthHealthState : register(t5);
RWTexture2D<float> Output : register(u0);
RWStructuredBuffer<float> PreviousModelInput : register(u1);
RWStructuredBuffer<uint> NearIdenticalHistoryOwnerOutput : register(u2);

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

bool CanonicalCoordinate(uint index, out float coordinate) {
    coordinate = 0.0f;
    float4 mapping_state = ShadowState[2];
    if (asuint(V2_STATE_RENDERER_AUTHORIZATION_BITS(mapping_state)) != V2_CONTRACT_TAG ||
        !V2JointPlaneConstantsValid() ||
        asuint(V2_STATE_JOINT_PLANE_MODE_BITS(mapping_state)) != v2_joint_plane_mode) {
        return false;
    }
    float4 active = ShadowState[0];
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
    bool skip_input_history = near_identical_request_flags == NEAR_IDENTICAL_MAP_SKIP_INPUT_HISTORY;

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

    if (all(id == uint3(0u, 0u, 0u))) {
        PublishNearIdenticalHistoryOwner(history_advances);
    }

    // The compact dispatch starts at zero as usual. Translate only after publishing the owner
    // from the physical origin. Use b0 even when the structured domain fails authentication so
    // every admitted destination still receives this dispatch's invalid-data zero.
    bool compact = compact_requested && DepthAnalysisContentValid();
    bool compact_dispatch = compact && skip_input_history;
    uint map_width = compact_dispatch ? analysis_content_right - analysis_content_left : target_w;
    if (id.x >= map_width || id.y >= target_h) {
        return;
    }
    uint2 position = uint2(id.x + (compact_dispatch ? analysis_content_left : 0u), id.y);
    if (compact && !compact_dispatch &&
        (position.x < analysis_content_left || position.x >= analysis_content_right)) {
        return;
    }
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
    float4 active = ShadowState[0];
    float requested = v2_requested_gain *
        (coordinate - V2_STATE_CONVERGENCE_CURVE(active) + V2_ZERO_ADJUSTMENT);
    float candidate = V2BoundDisplayParallax(requested);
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
