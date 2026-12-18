// Publish the completed matte and its depth owner. All targets are draw-local.
#include "include/depth_constants.hlsl"
#include "include/depth_coordinate_v2.hlsl"
#include "include/sbs_adaptive_state_contract.generated.hlsl"
#include "include/host_sbs_text_protection_layout.hlsl"
#include "include/host_sbs_root_receipt_layout.hlsl"

StructuredBuffer<uint4> GeometryState : register(t0);
StructuredBuffer<float4> DepthHealth : register(t1);
StructuredBuffer<uint> GivenVerdict : register(t2);
ByteAddressBuffer ActualRoot : register(t3);
RWByteAddressBuffer Step : register(u0);
RWStructuredBuffer<uint> Identity : register(u1);

cbuffer TextObservation : register(b2) {
    uint4 text_field;       // field width, height, 0, 0
    uint4 text_source;      // source width, height, 0, 0
    uint4 text_frame;       // source frame lo/hi, analysis generation lo/hi
    uint4 text_content;     // the picture's cells in the field, half open
    uint4 text_observation; // source time lo/hi, transaction token lo/hi
    uint4 text_request;     // postprocess mode, expected work, 1 when the mask can be used, the mask's source
    uint4 text_rows;        // a given mask's first row and row count in the analysed picture, 0, 0
};
static const uint MAX_SOURCE_EXTENT = V2_TEXT_BAND_MAX_EXTENT;

bool FiniteFloat(float value) {
    return (asuint(value) & 0x7f800000u) != 0x7f800000u;
}

bool PolicyValid() {
    return V2JointPlaneConstantsValid() &&
        FiniteFloat(v2_requested_gain) && v2_requested_gain > 0.0f &&
        all(uint2(v2_joint_observation_timestamp_low,
                  v2_joint_observation_timestamp_high) == text_observation.xy);
}

bool Band(out uint top, out uint height) {
    if (text_request.w == TEXT_SOURCE_GIVEN) {
        top = text_rows.x;
        height = text_rows.y;
        return height != 0u && top <= text_source.y && height <= text_source.y - top &&
            text_rows.z == 0u && text_rows.w == 0u;
    }
    return V2TextMaskComputeCrop(text_source.x, text_source.y, top, height) && height != 0u;
}
bool SourceValid() {
    return PolicyValid() && text_source.z == 0u && text_source.w == 0u &&
        text_source.x != 0u && text_source.y != 0u && text_source.x <= MAX_SOURCE_EXTENT &&
        text_source.y <= MAX_SOURCE_EXTENT &&
        text_field.x != 0u && text_field.y != 0u &&
        text_field.x <= 0xffffu && text_field.y <= 0xffffu &&
        text_field.z == 0u && text_field.w == 0u &&
        target_w == text_field.x && target_h == text_field.y &&
        text_content.x < text_content.z && text_content.y < text_content.w &&
        text_content.z <= text_field.x && text_content.w <= text_field.y &&
        all(text_content == DepthAnalysisContentCells()) &&
        any(text_frame.xy != 0u) && any(text_observation.xy != 0u) &&
        text_request.z <= 1u && text_request.w <= TEXT_SOURCE_GIVEN;
}
bool GeometryValid() {
    uint top, height;
    return SourceValid() && any(text_observation.zw != 0u) &&
        V2TextMaskFieldIsCalibrated(text_field.x, text_field.y) && Band(top, height);
}
bool RootCurrent(out bool network, out bool kept) {
    uint mode = text_request.x, expected = text_request.y;
    uint2 token = text_observation.zw, cookie = token ^ uint2(NEAR_IDENTICAL_TOKEN_LOW_COOKIE, NEAR_IDENTICAL_TOKEN_HIGH_COOKIE);
    uint decision = ActualRoot.Load(NEAR_IDENTICAL_DECISION_OFFSET);
    uint marker = ActualRoot.Load(NEAR_IDENTICAL_DECISION_RESERVED_OFFSET);
    network = marker == NEAR_IDENTICAL_OPTIONAL_RECEIPT_MAGIC;
    kept = decision == 0u;
    if ((mode != 1u && mode != 2u) || expected > 2u || decision > 1u || (kept && mode != 1u) ||
        (marker != 0u && (!network || expected != 1u))) return false;
    if (any(ActualRoot.Load4(NEAR_IDENTICAL_DECISION_OFFSET) !=
            uint4(decision, decision ^ NEAR_IDENTICAL_DECISION_COOKIE ^ marker, token)) ||
        any(ActualRoot.Load4(NEAR_IDENTICAL_DECISION_TOKEN_LOW_COOKIE_OFFSET) !=
            uint4(cookie, NEAR_IDENTICAL_RECEIPT_MAGIC, marker)) ||
        any(ActualRoot.Load4(NEAR_IDENTICAL_REQUEST_TOKEN_LOW_OFFSET) != uint4(token, cookie)) ||
        any(ActualRoot.Load4(NEAR_IDENTICAL_REQUEST_MAGIC_OFFSET) !=
            uint4(NEAR_IDENTICAL_REQUEST_MAGIC, expected,
                  expected != 0u ? (expected ^ NEAR_IDENTICAL_WORK_FLAGS_COOKIE) : 0u, 0u)))
        return false;
    uint4 head = uint4(1u, 1u, 1u, 0u);
    uint4 inferred = mode == 2u ? uint4(0u, 0u, 0u, 0u) : kept ? uint4(0u, 1u, 1u, 0u) : head;
    return all(ActualRoot.Load4(NEAR_IDENTICAL_INFER_ONE_OFFSET) == inferred) &&
        all(ActualRoot.Load4(NEAR_IDENTICAL_OBSERVATION_ONE_OFFSET) == head) &&
        all(ActualRoot.Load4(network ? NEAR_IDENTICAL_OPTIONAL_ONE_OFFSET :
                                       NEAR_IDENTICAL_SUBTITLE_RECORD_ONE_OFFSET) == head);
}

// The clock of the scene state in force: the observation the kept depth was inferred for.
uint2 SceneClock() {
    return GeometryState[V2_STATE_VECTOR_GAIN_LAST_OBSERVATION_LOW].xy;
}

uint IdentityWord(uint word, bool current, bool kept, uint band_top, uint band_height) {
    if (word == TEXT_IDENTITY_SCHEMA_WORD) return V2_TEXT_IDENTITY_SCHEMA;
    if (word == TEXT_IDENTITY_TAG_WORD) return V2_TEXT_IDENTITY_TAG;
    if (word == TEXT_IDENTITY_CURRENT_WORD) return current ? 1u : 0u;
    if (word >= TEXT_IDENTITY_FRAME_LOW_WORD && word < TEXT_IDENTITY_FRAME_END_WORD)
        return text_frame[word - TEXT_IDENTITY_FRAME_LOW_WORD];
    if (word == TEXT_IDENTITY_SOURCE_WIDTH_WORD) return text_source.x;
    if (word == TEXT_IDENTITY_SOURCE_HEIGHT_WORD) return text_source.y;
    if (word == TEXT_IDENTITY_BAND_TOP_WORD) return band_top;
    if (word == TEXT_IDENTITY_BAND_HEIGHT_WORD) return band_height;
    if (word == TEXT_IDENTITY_FIELD_WIDTH_WORD) return text_field.x;
    if (word == TEXT_IDENTITY_FIELD_HEIGHT_WORD) return text_field.y;
    if (word >= TEXT_IDENTITY_CONTENT_LEFT_WORD && word < TEXT_IDENTITY_CONTENT_END_WORD)
        return text_content[word - TEXT_IDENTITY_CONTENT_LEFT_WORD];
    // The draw binds the mask to the scene by this clock. A kept depth has its own.
    if (word == TEXT_IDENTITY_SCENE_CLOCK_LOW_WORD) return kept ? SceneClock().x : text_observation.x;
    if (word == TEXT_IDENTITY_SCENE_CLOCK_HIGH_WORD) return kept ? SceneClock().y : text_observation.y;
    if (word == TEXT_IDENTITY_RECIPE_WORD) return V2_TEXT_IDENTITY_RECIPE;
    if (word == V2_TEXT_IDENTITY_MATTE_VALID_WORD) return current ? 1u : 0u;
    if (word == TEXT_IDENTITY_OBSERVATION_LOW_WORD) return text_observation.x;
    if (word == TEXT_IDENTITY_OBSERVATION_HIGH_WORD) return text_observation.y;
    return 0u;
}

bool SceneReady(bool kept) {
    uint vector_count, stride;
    GeometryState.GetDimensions(vector_count, stride);
    if (vector_count * 4u != V2_SHADOW_STATE_WORD_COUNT || stride != 16u || !PolicyValid()) return false;
    float4 active = asfloat(GeometryState[0u]);
    float4 control = asfloat(GeometryState[1u]);
    uint4 mapping = GeometryState[2u];
    V2AdaptiveCameraState camera;
    camera.clock = GeometryState[3u];
    camera.target = GeometryState[4u];
    camera.seed_times = GeometryState[5u];
    camera.seed_values = GeometryState[6u];
    uint2 now = text_observation.xy;
    return V2CameraStateWithAdaptiveStateValid(active, control, mapping, camera) &&
        V2_STATE_FRAME_VALID(control) == 1.0f &&
        mapping.y == V2_CONTRACT_TAG && mapping.z == V2_ADAPTIVE_POLICY_ID &&
        any(now != 0u) &&
        (kept ? any(camera.clock.xy != 0u) && !V2ClockAfter(camera.clock.xy, now) :
                all(camera.clock.xy == now)) &&
        asuint(SBS_STATE_CONTRACT_TAG_BITS(
            DepthHealth[SBS_STATE_VECTOR_CONTRACT_TAG_BITS])) == SBS_ADAPTIVE_STATE_CONTRACT_TAG &&
        asuint(V2_STATE_CONTROL_RESERVED_0(control)) == 0u;
}
[numthreads(1, 1, 1)]
void begin_main() {
    Step.Store4(TEXT_STEP_MASK_ARGUMENTS, uint4(0u, 0u, 0u, 0u));
    // A held root publishes nothing new: state, identity and counts stay the previous
    // observation's, and no pass is armed.
    if (any(ActualRoot.Load3(NEAR_IDENTICAL_OBSERVATION_ONE_OFFSET) == 0u)) return;

    uint band_top = 0u, band_height = 0u;
    bool network = false, kept = false;
    bool geometry = GeometryValid() && Band(band_top, band_height);
    bool root = geometry && RootCurrent(network, kept);
    // A given mask was made when the frame was submitted and needs no network; the network's
    // mask needs the network to have run for this root.
    bool given = text_request.w == TEXT_SOURCE_GIVEN;
    bool source = given ? !network : network;
    bool current = root && source && text_request.z == 1u;
    kept = root && kept;
    Step.Store4(0u, uint4(current ? TEXT_STEP_CURRENT : TEXT_STEP_UNAVAILABLE,
                          !geometry ? 1u : !root ? 2u : !source ? 3u : !current ? 4u : 0u,
                          kept ? 1u : 0u, 0u));
    [loop]
    for (uint identity = 0u; identity < V2_TEXT_IDENTITY_WORD_COUNT; ++identity)
        Identity[identity] = IdentityWord(identity, current, kept, band_top, band_height);
    Identity[TEXT_IDENTITY_SCENE_READY_WORD] = root && SceneReady(kept) ? 1u : 0u;
    if (!current) return;
    if (!given)
        Step.Store4(TEXT_STEP_MASK_ARGUMENTS, uint4((text_source.x + TEXT_MASK_TILE - 1u) / TEXT_MASK_TILE,
                                                    (band_height + TEXT_MASK_TILE - 1u) / TEXT_MASK_TILE, 1u, 0u));
    Identity[TEXT_IDENTITY_GIVEN_INK_WORD] = given ? GivenVerdict[TEXT_GIVEN_VERDICT_INK] : 0u;
}
