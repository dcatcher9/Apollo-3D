// What a picture leaves for the next one besides its field: the picture itself for the comparison
// that lets a still picture keep its depth, the record that names its owner, and the health words.
//
// Runs once per inferred picture, after the passes of the depth field. A picture that keeps the
// last depth dispatches nothing here, so all of it stays the owner's.
StructuredBuffer<float> CurrentModelInput : register(t1);
RWStructuredBuffer<float> PreviousModelInput : register(u0);
RWStructuredBuffer<uint> NearIdenticalHistoryOwnerOutput : register(u1);
RWStructuredBuffer<float4> DepthHealthState : register(u2);

#include "include/depth_constants.hlsl"
#include "include/depth_coordinate_v2_contract.generated.hlsl"
#include "include/sbs_adaptive_state_contract.generated.hlsl"
#include "include/host_sbs_near_identical_constants.hlsl"
#include "include/host_sbs_near_identical_history_owner.hlsl"

StructuredBuffer<DepthFieldState> State : register(t0);

static const uint SKIP_INPUT_HISTORY = 1u << 3u;            // near_identical_history_skip_input

void PublishHealth(DepthFieldState state, bool valid) {
    uint4 counters = asuint(DepthHealthState[SBS_STATE_VECTOR_EMPTY_RAW_COUNT]);
    float4 telemetry = DepthHealthState[SBS_STATE_VECTOR_VALID_DEPTH_FRACTION];
    bool collapsed = valid && state.near_tail - state.far_tail <=
        max(1.0f, max(abs(state.far_tail), abs(state.near_tail))) * 1.0e-5f;
    if (valid) {
        // The scale is the root of four times the range, see depth_field_range_cs.hlsl.
        SBS_STATE_EFFECTIVE_RAW_RANGE_WIDTH(telemetry) = 0.25f * state.scale * state.scale;
        SBS_STATE_DEPTH_READY(telemetry) = 1.0f;
        if (collapsed) {
            SBS_STATE_COLLAPSED_RAW_COUNT(counters) =
                min(SBS_STATE_COLLAPSED_RAW_COUNT(counters) + 1u, SBS_ADAPTIVE_STATE_COUNTER_MAX);
        }
    } else {
        SBS_STATE_EMPTY_RAW_COUNT(counters) =
            min(SBS_STATE_EMPTY_RAW_COUNT(counters) + 1u, SBS_ADAPTIVE_STATE_COUNTER_MAX);
    }
    SBS_STATE_VALID_DEPTH_FRACTION(telemetry) = state.finite_share;
    SBS_STATE_RANGE_COLLAPSED(telemetry) = collapsed ? 1.0f : 0.0f;
    DepthHealthState[SBS_STATE_VECTOR_EMPTY_RAW_COUNT] = asfloat(counters);
    DepthHealthState[SBS_STATE_VECTOR_VALID_DEPTH_FRACTION] = telemetry;
}

void PublishOwner(bool valid) {
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_CONTRACT_TAG] = 0u;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_CONTRACT_SCHEMA] = NEAR_IDENTICAL_HISTORY_OWNER_SCHEMA;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_FRAME_LOW] = near_identical_current_frame_low;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_FRAME_HIGH] = near_identical_current_frame_high;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_DOMAIN_TAG_LOW] = near_identical_domain_tag_low;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_DOMAIN_TAG_HIGH] = near_identical_domain_tag_high;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_TARGET_WIDTH] = target_w;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_TARGET_HEIGHT] = target_h;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_OBSERVATION_TIMESTAMP_LOW] = near_identical_observation_timestamp_low;
    NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_OBSERVATION_TIMESTAMP_HIGH] = near_identical_observation_timestamp_high;
    bool owner_valid = valid &&
        asuint(SBS_STATE_CONTRACT_TAG_BITS(DepthHealthState[SBS_STATE_VECTOR_CONTRACT_TAG_BITS])) == SBS_ADAPTIVE_STATE_CONTRACT_TAG &&
        (near_identical_current_frame_low | near_identical_current_frame_high) != 0u &&
        (near_identical_domain_tag_low | near_identical_domain_tag_high) != 0u &&
        (near_identical_observation_timestamp_low | near_identical_observation_timestamp_high) != 0u &&
        DepthAnalysisContentValid() && near_identical_stream_frame_delta == 0u &&
        NearIdenticalWorkValid(near_identical_expected_work) &&
        near_identical_expected_work_cookie ==
            (near_identical_expected_work == 0u ? 0u : near_identical_expected_work ^ NEAR_IDENTICAL_WORK_FLAGS_COOKIE);
    DeviceMemoryBarrier();
    if (owner_valid) {
        NearIdenticalHistoryOwnerOutput[NEAR_IDENTICAL_HISTORY_WORD_CONTRACT_TAG] = NEAR_IDENTICAL_HISTORY_OWNER_TAG;
    }
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    DepthFieldState state = State[0];
    // A picture without a valid depth leaves the last comparison picture in place but closes its
    // owner record, so nothing is compared with it again.
    bool valid = state.tag == V2_CONTRACT_TAG && state.authorised == V2_CONTRACT_TAG;
    if (valid && near_identical_request_flags != SKIP_INPUT_HISTORY && id.x < target_w && id.y < target_h) {
        uint plane = target_w * target_h;
        uint index = id.y * target_w + id.x;
        PreviousModelInput[index] = CurrentModelInput[index];
        PreviousModelInput[index + plane] = CurrentModelInput[index + plane];
        PreviousModelInput[index + 2u * plane] = CurrentModelInput[index + 2u * plane];
    }
    if (all(id == 0u)) {
        PublishHealth(state, valid);
        PublishOwner(valid);
    }
}
