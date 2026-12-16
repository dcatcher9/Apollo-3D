// GPU-only near-identical proposal, authenticated branch receipt, and postprocess gating. The
// mandatory GPU-undecided preprocess has already compared its committed calibrated NCHW output
// with independently owned state-1 history. The CPU never maps this evidence or decision.

#include "include/host_sbs_near_identical_compare.hlsl"

StructuredBuffer<NearIdenticalTileEvidence> NearIdenticalTileInput : register(t2);
StructuredBuffer<uint> NearIdenticalHistoryOwner : register(t3);
Texture2D<float> NearIdenticalPreviousDepth : register(t5);
RWByteAddressBuffer NearIdenticalDecision : register(u3);
RWTexture2D<float> NearIdenticalReuseDepthOutput : register(u4);

#include "include/depth_constants.hlsl"
#include "include/depth_coordinate_v2_contract.generated.hlsl"
#include "include/host_sbs_near_identical_constants.hlsl"
#include "include/host_sbs_near_identical_history_owner.hlsl"

// The field the mask network's observation was made for, which the finalizer compares with the
// depth history's own: its extent, two zero words, and the picture's cells in it.
cbuffer NearIdenticalTextMaskConstants : register(b2) {
    uint near_identical_text_mask_field_width;
    uint near_identical_text_mask_field_height;
    uint2 near_identical_text_mask_reserved;
    uint4 near_identical_text_mask_tensor_content;
};

// The single-high finalizer binds the same immutable high-grid depth constants at b0 and b3.
// Keeping the second binding explicit authenticates that every indirect spatial command targets
// the exact grid/content tuple owned by the current depth history.
cbuffer NearIdenticalGeometryConstants : register(b3) {
    uint near_identical_geometry_width;
    uint near_identical_geometry_height;
    uint near_identical_geometry_color_mode;
    float near_identical_geometry_ema_alpha;
    float near_identical_geometry_minmax_alpha;
    uint near_identical_geometry_reduce_threads;
    float near_identical_geometry_ema_edge_change;
    float near_identical_geometry_ema_edge_gradient;
    float near_identical_geometry_ema_edge_strength;
    uint near_identical_geometry_content_left;
    uint near_identical_geometry_content_top;
    uint near_identical_geometry_content_right;
    uint near_identical_geometry_content_bottom;
    uint3 near_identical_geometry_reserved;
};

#define NEAR_IDENTICAL_REQUEST_AUTHORIZED (1u << 0u)
#define NEAR_IDENTICAL_REQUEST_FORCE_INFER (1u << 1u)
#define NEAR_IDENTICAL_RESOLVE_THREADS 64u
#define NEAR_IDENTICAL_REDUCE_ELEMENTS_PER_GROUP 256u
#define NEAR_IDENTICAL_RESOLVE_FLAG_MALFORMED (1u << 0u)
#define NEAR_IDENTICAL_RESOLVE_FLAG_LOCAL_VETO (1u << 1u)

#define NEAR_IDENTICAL_DECISION_REUSE 0u
#define NEAR_IDENTICAL_DECISION_INFER 1u
#define NEAR_IDENTICAL_DECISION_COOKIE 0xD1EC15A5u
#define NEAR_IDENTICAL_TOKEN_LOW_COOKIE 0xA3756C91u
#define NEAR_IDENTICAL_TOKEN_HIGH_COOKIE 0x5C8A936Eu
#define NEAR_IDENTICAL_PROPOSAL_MAGIC 0x504F5250u
#define NEAR_IDENTICAL_RECEIPT_MAGIC 0x47524243u
#define NEAR_IDENTICAL_REQUEST_MAGIC 0x54535152u
#define NEAR_IDENTICAL_OPTIONAL_RECEIPT_MAGIC 0x52434F4Fu

uint NearIdenticalTileAxisGroups(uint dimension) {
    return dimension / 16u + (dimension % 16u != 0u ? 1u : 0u);
}

#define NEAR_IDENTICAL_DECISION_OFFSET 0u
#define NEAR_IDENTICAL_DECISION_COOKIE_OFFSET 4u
#define NEAR_IDENTICAL_DECISION_TOKEN_LOW_OFFSET 8u
#define NEAR_IDENTICAL_DECISION_TOKEN_HIGH_OFFSET 12u
#define NEAR_IDENTICAL_DECISION_TOKEN_LOW_COOKIE_OFFSET 16u
#define NEAR_IDENTICAL_DECISION_TOKEN_HIGH_COOKIE_OFFSET 20u
#define NEAR_IDENTICAL_DECISION_MAGIC_OFFSET 24u
#define NEAR_IDENTICAL_DECISION_RESERVED_OFFSET 28u
#define NEAR_IDENTICAL_REQUEST_TOKEN_LOW_OFFSET 32u
#define NEAR_IDENTICAL_REQUEST_TOKEN_HIGH_OFFSET 36u
#define NEAR_IDENTICAL_REQUEST_TOKEN_LOW_COOKIE_OFFSET 40u
#define NEAR_IDENTICAL_REQUEST_TOKEN_HIGH_COOKIE_OFFSET 44u
#define NEAR_IDENTICAL_REQUEST_MAGIC_OFFSET 48u
#define NEAR_IDENTICAL_REQUEST_WORK_FLAGS_OFFSET 52u
#define NEAR_IDENTICAL_REQUEST_WORK_FLAGS_COOKIE_OFFSET 56u
#define NEAR_IDENTICAL_REQUEST_RESERVED_OFFSET 60u
#define NEAR_IDENTICAL_INFER_REDUCE_OFFSET 64u
#define NEAR_IDENTICAL_INFER_ONE_OFFSET 80u
#define NEAR_IDENTICAL_INFER_GRID16_OFFSET 96u
#define NEAR_IDENTICAL_INFER_COLUMNS_OFFSET 128u
#define NEAR_IDENTICAL_INFER_ROWS_OFFSET 144u
#define NEAR_IDENTICAL_REUSE_GRID16_OFFSET 160u
// Bytes 176..207 are reserved. The finalizer publishes them as zero for every root.
#define NEAR_IDENTICAL_RESERVED_176_OFFSET 176u
#define NEAR_IDENTICAL_RESERVED_192_OFFSET 192u
#define NEAR_IDENTICAL_OPTIONAL_ONE_OFFSET 208u
#define NEAR_IDENTICAL_SUBTITLE_RECORD_ONE_OFFSET 224u
#define NEAR_IDENTICAL_OBSERVATION_ONE_OFFSET 240u

groupshared uint4 NearIdenticalResolvePrimary[NEAR_IDENTICAL_RESOLVE_THREADS];
groupshared uint NearIdenticalResolveFlags[NEAR_IDENTICAL_RESOLVE_THREADS];
groupshared uint NearIdenticalResolveContrast[NEAR_IDENTICAL_RESOLVE_THREADS];

bool NearIdenticalOwnerIsNewer() {
    return near_identical_current_frame_high > near_identical_baseline_frame_high ||
        (near_identical_current_frame_high == near_identical_baseline_frame_high &&
         near_identical_current_frame_low > near_identical_baseline_frame_low);
}

bool NearIdenticalHistoryOwnerMatchesRequest() {
    uint owner_frame_low =
        NearIdenticalHistoryOwner[NEAR_IDENTICAL_HISTORY_WORD_FRAME_LOW];
    uint owner_frame_high =
        NearIdenticalHistoryOwner[NEAR_IDENTICAL_HISTORY_WORD_FRAME_HIGH];
    bool owner_at_or_before_host_baseline =
        owner_frame_high < near_identical_baseline_frame_high ||
        (owner_frame_high == near_identical_baseline_frame_high &&
         owner_frame_low <= near_identical_baseline_frame_low);
    // PreviousModelInput and this owner advance only on an authenticated infer. The host baseline
    // names a confirmed infer owner. Every admitted candidate compares cumulatively against that
    // owner; reuse never advances the comparison baseline.
    bool owner_precedes_current =
        owner_frame_high < near_identical_current_frame_high ||
        (owner_frame_high == near_identical_current_frame_high &&
         owner_frame_low < near_identical_current_frame_low);
    bool owner_order_valid =
        (owner_frame_low != 0u || owner_frame_high != 0u) &&
        owner_at_or_before_host_baseline && owner_precedes_current;
    uint owner_timestamp_low = NearIdenticalHistoryOwner[
        NEAR_IDENTICAL_HISTORY_WORD_OBSERVATION_TIMESTAMP_LOW];
    uint owner_timestamp_high = NearIdenticalHistoryOwner[
        NEAR_IDENTICAL_HISTORY_WORD_OBSERVATION_TIMESTAMP_HIGH];
    bool observation_not_regressed =
        near_identical_observation_timestamp_high > owner_timestamp_high ||
        (near_identical_observation_timestamp_high == owner_timestamp_high &&
         near_identical_observation_timestamp_low >= owner_timestamp_low);
    bool observation_order_valid =
        (owner_timestamp_low != 0u || owner_timestamp_high != 0u) &&
        (near_identical_observation_timestamp_low != 0u ||
         near_identical_observation_timestamp_high != 0u) &&
        observation_not_regressed;
    return
        NearIdenticalHistoryOwner[NEAR_IDENTICAL_HISTORY_WORD_CONTRACT_TAG] ==
            NEAR_IDENTICAL_HISTORY_OWNER_TAG &&
        NearIdenticalHistoryOwner[NEAR_IDENTICAL_HISTORY_WORD_CONTRACT_SCHEMA] ==
            NEAR_IDENTICAL_HISTORY_OWNER_SCHEMA &&
        owner_order_valid && observation_order_valid &&
        NearIdenticalHistoryOwner[NEAR_IDENTICAL_HISTORY_WORD_DOMAIN_TAG_LOW] ==
            near_identical_domain_tag_low &&
        NearIdenticalHistoryOwner[NEAR_IDENTICAL_HISTORY_WORD_DOMAIN_TAG_HIGH] ==
            near_identical_domain_tag_high &&
        NearIdenticalHistoryOwner[NEAR_IDENTICAL_HISTORY_WORD_TARGET_WIDTH] == target_w &&
        NearIdenticalHistoryOwner[NEAR_IDENTICAL_HISTORY_WORD_TARGET_HEIGHT] == target_h;
}

uint NearIdenticalExpectedReduceGroups() {
    uint target_elements = target_w * target_h;
    uint groups = target_elements / NEAR_IDENTICAL_REDUCE_ELEMENTS_PER_GROUP;
    groups += target_elements % NEAR_IDENTICAL_REDUCE_ELEMENTS_PER_GROUP != 0u ? 1u : 0u;
    return min(NEAR_IDENTICAL_RESOLVE_THREADS, max(1u, groups));
}

void NearIdenticalWriteDispatchArgs(uint byte_offset, uint x, uint y, uint z) {
    NearIdenticalDecision.Store4(byte_offset, uint4(x, y, z, 0u));
}

bool NearIdenticalGeometryConstantsValid() {
    uint4 geometry_content = uint4(
        near_identical_geometry_content_left,
        near_identical_geometry_content_top,
        near_identical_geometry_content_right,
        near_identical_geometry_content_bottom);
    bool ordinary =
        near_identical_geometry_width == target_w &&
        near_identical_geometry_height == target_h &&
        all(geometry_content == DepthAnalysisContentCells());
    return
        near_identical_geometry_width > 0u &&
        near_identical_geometry_height > 0u &&
        near_identical_geometry_color_mode == color_mode &&
        all(near_identical_geometry_reserved == uint3(0u, 0u, 0u)) &&
        ordinary;
}

bool NearIdenticalPublicationConstantsValid() {
    bool request_valid =
        (near_identical_request_flags == NEAR_IDENTICAL_REQUEST_AUTHORIZED ||
         near_identical_request_flags == NEAR_IDENTICAL_REQUEST_FORCE_INFER) &&
        (near_identical_request_token_low != 0u ||
         near_identical_request_token_high != 0u) &&
        (near_identical_current_frame_low != 0u ||
         near_identical_current_frame_high != 0u) &&
        NearIdenticalWorkValid(near_identical_expected_work) &&
        near_identical_expected_work_cookie ==
            (near_identical_expected_work == 0u ? 0u :
             near_identical_expected_work ^ NEAR_IDENTICAL_WORK_FLAGS_COOKIE);
    if (!request_valid || !NearIdenticalGeometryConstantsValid()) {
        return false;
    }
    if (near_identical_expected_work == 0u) {
        return true;
    }
    return
        near_identical_text_mask_field_width == near_identical_geometry_width &&
        near_identical_text_mask_field_height == near_identical_geometry_height &&
        all(near_identical_text_mask_tensor_content == uint4(
            near_identical_geometry_content_left,
            near_identical_geometry_content_top,
            near_identical_geometry_content_right,
            near_identical_geometry_content_bottom)) &&
        V2TextMaskFieldIsCalibrated(
            near_identical_text_mask_field_width, near_identical_text_mask_field_height);
}

// Authenticate the complete joint request/receipt pair without CPU readback. A CPU-known force
// transaction still completes its observation, without the mask network, when this proof is
// malformed.
bool NearIdenticalReceiptValid(
    out uint decision,
    out bool optional_text_mask) {
    decision = NearIdenticalDecision.Load(NEAR_IDENTICAL_DECISION_OFFSET);
    uint request_work = NearIdenticalDecision.Load(
        NEAR_IDENTICAL_REQUEST_WORK_FLAGS_OFFSET);
    optional_text_mask = false;
    uint decision_token_low = NearIdenticalDecision.Load(
        NEAR_IDENTICAL_DECISION_TOKEN_LOW_OFFSET);
    uint decision_token_high = NearIdenticalDecision.Load(
        NEAR_IDENTICAL_DECISION_TOKEN_HIGH_OFFSET);
    uint request_token_low = NearIdenticalDecision.Load(
        NEAR_IDENTICAL_REQUEST_TOKEN_LOW_OFFSET);
    uint request_token_high = NearIdenticalDecision.Load(
        NEAR_IDENTICAL_REQUEST_TOKEN_HIGH_OFFSET);
    uint optional_marker = NearIdenticalDecision.Load(
        NEAR_IDENTICAL_DECISION_RESERVED_OFFSET);
    bool request_valid = NearIdenticalPublicationConstantsValid() &&
        request_token_low == near_identical_request_token_low &&
        request_token_high == near_identical_request_token_high &&
        request_work == near_identical_expected_work &&
        NearIdenticalWorkValid(request_work) &&
        NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_MAGIC_OFFSET) ==
            NEAR_IDENTICAL_REQUEST_MAGIC &&
        NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_TOKEN_LOW_COOKIE_OFFSET) ==
            (request_token_low ^ NEAR_IDENTICAL_TOKEN_LOW_COOKIE) &&
        NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_TOKEN_HIGH_COOKIE_OFFSET) ==
            (request_token_high ^ NEAR_IDENTICAL_TOKEN_HIGH_COOKIE) &&
        NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_WORK_FLAGS_COOKIE_OFFSET) ==
            (request_work == 0u ?
                0u : request_work ^ NEAR_IDENTICAL_WORK_FLAGS_COOKIE) &&
        NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_RESERVED_OFFSET) == 0u;
    bool receipt_valid = request_valid &&
        decision_token_low == request_token_low &&
        decision_token_high == request_token_high &&
        NearIdenticalDecision.Load(NEAR_IDENTICAL_DECISION_MAGIC_OFFSET) ==
            NEAR_IDENTICAL_RECEIPT_MAGIC &&
        (decision == NEAR_IDENTICAL_DECISION_REUSE ||
         decision == NEAR_IDENTICAL_DECISION_INFER) &&
        NearIdenticalDecision.Load(NEAR_IDENTICAL_DECISION_COOKIE_OFFSET) ==
            (decision ^ NEAR_IDENTICAL_DECISION_COOKIE ^ optional_marker) &&
        NearIdenticalDecision.Load(NEAR_IDENTICAL_DECISION_TOKEN_LOW_COOKIE_OFFSET) ==
            (decision_token_low ^ NEAR_IDENTICAL_TOKEN_LOW_COOKIE) &&
        NearIdenticalDecision.Load(NEAR_IDENTICAL_DECISION_TOKEN_HIGH_COOKIE_OFFSET) ==
            (decision_token_high ^ NEAR_IDENTICAL_TOKEN_HIGH_COOKIE) &&
        (optional_marker == 0u ||
         (optional_marker == NEAR_IDENTICAL_OPTIONAL_RECEIPT_MAGIC &&
          request_work == NEAR_IDENTICAL_WORK_OPTIONAL_TEXT_MASK));
    optional_text_mask = receipt_valid &&
        optional_marker == NEAR_IDENTICAL_OPTIONAL_RECEIPT_MAGIC;
    return receipt_valid;
}

// A conditional joint refresh also authenticates its comparison/reduction geometry. The common
// request/receipt check above supplies the one branch authority for both depth and subtitles.
bool NearIdenticalDepthConstantsValid() {
    return
        near_identical_request_flags == NEAR_IDENTICAL_REQUEST_AUTHORIZED &&
        near_identical_tile_group_width == NearIdenticalTileAxisGroups(target_w) &&
        near_identical_tile_group_height == NearIdenticalTileAxisGroups(target_h) &&
        near_identical_tile_group_count ==
            near_identical_tile_group_width * near_identical_tile_group_height &&
        near_identical_reduce_groups == NearIdenticalExpectedReduceGroups() &&
        near_identical_stream_frame_delta > 0u &&
        near_identical_stream_frame_delta <= 65535u &&
        NearIdenticalOwnerIsNewer();
}

// The CPU has already published the complete current RQST and cleared this proposal/args record
// in one ordered UpdateSubresource. CUDA must replace the tag-last PROP below with a CBRG receipt
// after the actual branch.
[numthreads(NEAR_IDENTICAL_RESOLVE_THREADS, 1, 1)]
void resolve_main(uint3 group_thread : SV_GroupThreadID) {
    uint linear_thread = group_thread.x;
    uint4 primary = 0u;
    uint contrast = 0u;
    uint tile_buffer_count = 0u;
    uint tile_buffer_stride = 0u;
    NearIdenticalTileInput.GetDimensions(tile_buffer_count, tile_buffer_stride);
    uint expected_tile_width = NearIdenticalTileAxisGroups(target_w);
    uint expected_tile_height = NearIdenticalTileAxisGroups(target_h);
    bool expected_tile_count_valid = expected_tile_width != 0u &&
        expected_tile_height <=
            0xffffffffu / max(expected_tile_width, 1u);
    uint expected_tile_count = expected_tile_count_valid ?
        expected_tile_width * expected_tile_height : 0u;
    bool tile_buffer_valid = expected_tile_count_valid &&
        tile_buffer_stride == 4u * 4u &&
        tile_buffer_count == expected_tile_count;
    uint resolve_flags = !tile_buffer_valid ||
        near_identical_tile_group_count != expected_tile_count ?
            NEAR_IDENTICAL_RESOLVE_FLAG_MALFORMED : 0u;
    uint tile_limit = tile_buffer_valid ?
        min(near_identical_tile_group_count, tile_buffer_count) : 0u;
    for (uint tile_index = linear_thread;
         tile_index < tile_limit;
         tile_index += NEAR_IDENTICAL_RESOLVE_THREADS) {
        NearIdenticalTileEvidence tile = NearIdenticalTileInput[tile_index];
        primary += uint4(
            tile.admitted,
            tile.medium_changed,
            tile.strong_changed,
            tile.nonfinite);
        bool tile_well_formed =
            tile.admitted <= NEAR_IDENTICAL_TILE_THREADS &&
            tile.medium_changed <= tile.admitted &&
            tile.strong_changed <= tile.admitted &&
            tile.nonfinite <= tile.admitted;
        if (!tile_well_formed) {
            resolve_flags |= NEAR_IDENTICAL_RESOLVE_FLAG_MALFORMED;
        }
        if (tile_well_formed && tile.admitted >= 64u) {
            if (tile.strong_changed * 4u > tile.admitted * 3u) {
                resolve_flags |= NEAR_IDENTICAL_RESOLVE_FLAG_LOCAL_VETO;
            }
            // Count strong changes across the picture, discounting isolated speckles per
            // tile. A thin moving edge can cross many tiles without filling any one tile.
            contrast += tile.strong_changed - min(tile.strong_changed, 4u);
        }
    }
    NearIdenticalResolvePrimary[linear_thread] = primary;
    NearIdenticalResolveFlags[linear_thread] = resolve_flags;
    NearIdenticalResolveContrast[linear_thread] = contrast;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint stride = NEAR_IDENTICAL_RESOLVE_THREADS / 2u;
         stride > 0u;
         stride >>= 1u) {
        if (linear_thread < stride) {
            NearIdenticalResolvePrimary[linear_thread] +=
                NearIdenticalResolvePrimary[linear_thread + stride];
            NearIdenticalResolveFlags[linear_thread] |=
                NearIdenticalResolveFlags[linear_thread + stride];
            NearIdenticalResolveContrast[linear_thread] +=
                NearIdenticalResolveContrast[linear_thread + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (linear_thread == 0u) {
        NearIdenticalDecision.Store(NEAR_IDENTICAL_DECISION_MAGIC_OFFSET, 0u);
        uint expected_admitted = DepthAnalysisContentValid() ?
            (analysis_content_right - analysis_content_left) *
                (analysis_content_bottom - analysis_content_top) :
            0u;
        bool constants_valid =
            near_identical_request_flags == NEAR_IDENTICAL_REQUEST_AUTHORIZED &&
            (near_identical_request_token_low != 0u ||
             near_identical_request_token_high != 0u) &&
            near_identical_reduce_groups == NearIdenticalExpectedReduceGroups() &&
            near_identical_stream_frame_delta == 0u &&
            NearIdenticalWorkValid(near_identical_expected_work) &&
            near_identical_expected_work_cookie ==
                (near_identical_expected_work == 0u ? 0u :
                 near_identical_expected_work ^ NEAR_IDENTICAL_WORK_FLAGS_COOKIE);
        bool request_record_valid =
            NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_MAGIC_OFFSET) ==
                NEAR_IDENTICAL_REQUEST_MAGIC &&
            NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_TOKEN_LOW_OFFSET) ==
                near_identical_request_token_low &&
            NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_TOKEN_HIGH_OFFSET) ==
                near_identical_request_token_high &&
            NearIdenticalDecision.Load(
                NEAR_IDENTICAL_REQUEST_TOKEN_LOW_COOKIE_OFFSET) ==
                (near_identical_request_token_low ^ NEAR_IDENTICAL_TOKEN_LOW_COOKIE) &&
            NearIdenticalDecision.Load(
                NEAR_IDENTICAL_REQUEST_TOKEN_HIGH_COOKIE_OFFSET) ==
                (near_identical_request_token_high ^ NEAR_IDENTICAL_TOKEN_HIGH_COOKIE) &&
            NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_WORK_FLAGS_OFFSET) ==
                near_identical_expected_work &&
            NearIdenticalWorkValid(
                NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_WORK_FLAGS_OFFSET)) &&
            NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_WORK_FLAGS_COOKIE_OFFSET) ==
                (NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_WORK_FLAGS_OFFSET) == 0u ?
                    0u :
                    (NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_WORK_FLAGS_OFFSET) ^
                     NEAR_IDENTICAL_WORK_FLAGS_COOKIE)) &&
            NearIdenticalDecision.Load(NEAR_IDENTICAL_REQUEST_RESERVED_OFFSET) == 0u;
        bool tile_shape_valid =
            tile_buffer_valid &&
            near_identical_tile_group_width == NearIdenticalTileAxisGroups(target_w) &&
            near_identical_tile_group_height == NearIdenticalTileAxisGroups(target_h) &&
            near_identical_tile_group_count ==
                near_identical_tile_group_width * near_identical_tile_group_height;
        bool request_authorized = constants_valid && request_record_valid;
        bool owner_valid =
            request_authorized && NearIdenticalOwnerIsNewer() &&
            (near_identical_domain_tag_low != 0u ||
             near_identical_domain_tag_high != 0u) &&
            NearIdenticalHistoryOwnerMatchesRequest();
        bool evidence_complete =
            owner_valid && tile_shape_valid && expected_admitted > 0u &&
            NearIdenticalResolvePrimary[0].x == expected_admitted;
        bool counters_well_formed =
            (NearIdenticalResolveFlags[0] &
             NEAR_IDENTICAL_RESOLVE_FLAG_MALFORMED) == 0u &&
            NearIdenticalResolvePrimary[0].y <= NearIdenticalResolvePrimary[0].x &&
            NearIdenticalResolvePrimary[0].z <= NearIdenticalResolvePrimary[0].x &&
            NearIdenticalResolvePrimary[0].w <= NearIdenticalResolvePrimary[0].x;
        bool all_finite = evidence_complete && counters_well_formed &&
            NearIdenticalResolvePrimary[0].w == 0u;
        bool global_quiet =
            NearIdenticalResolvePrimary[0].z * 40u <=
                NearIdenticalResolvePrimary[0].x &&
            NearIdenticalResolvePrimary[0].y * 10u <=
                NearIdenticalResolvePrimary[0].x;
        bool supported_tiles_quiet =
            (NearIdenticalResolveFlags[0] &
             NEAR_IDENTICAL_RESOLVE_FLAG_LOCAL_VETO) == 0u;
        // Measure contrast against changed pixels, not the entire frame. Allow a small
        // absolute remainder and the same 1:4 strong/medium ratio as the global limits.
        bool contrast_quiet = NearIdenticalResolveContrast[0] * 4u <=
            NearIdenticalResolvePrimary[0].y + 64u;
        uint proposal = all_finite && global_quiet && supported_tiles_quiet && contrast_quiet ?
            NEAR_IDENTICAL_DECISION_REUSE : NEAR_IDENTICAL_DECISION_INFER;
        // Publish the 32-byte proposal as two naturally aligned vectors, with the tag lane zero.
        // This is also the exact pair of 128-bit records consumed by the CUDA bridge.
        NearIdenticalDecision.Store4(
            NEAR_IDENTICAL_DECISION_OFFSET,
            uint4(
                proposal,
                proposal ^ NEAR_IDENTICAL_DECISION_COOKIE,
                near_identical_request_token_low,
                near_identical_request_token_high));
        NearIdenticalDecision.Store4(
            NEAR_IDENTICAL_DECISION_TOKEN_LOW_COOKIE_OFFSET,
            uint4(
                near_identical_request_token_low ^ NEAR_IDENTICAL_TOKEN_LOW_COOKIE,
                near_identical_request_token_high ^ NEAR_IDENTICAL_TOKEN_HIGH_COOKIE,
                0u,
                0u));
        DeviceMemoryBarrier();
        // CUDA cannot revalidate the detector constants. Publish PROP only when the request was
        // authorized; otherwise the missing tag makes the setter fail depth open to infer while
        // keeping the optional text mask handle off.
        if (request_authorized) {
            NearIdenticalDecision.Store(
                NEAR_IDENTICAL_DECISION_MAGIC_OFFSET,
                NEAR_IDENTICAL_PROPOSAL_MAGIC);
        }
    }
}

// Every interop resource has been unmapped. One direct finalizer validates the joint refresh
// authority and writes the argument records the postprocess passes run from. For the text
// protection it writes three proof records and no subtitle state: the mask network's child ran
// (208), an observation completed without it (224), an observation completed (240). The text
// of a frame is observed whether its depth was inferred or kept: a committed reuse is an
// observation too, made against the depth that is kept. A forced root keeps its host-authored
// direct depth dispatches; only a GPU-undecided root has its depth argument records written
// here.
[numthreads(1, 1, 1)]
void finalize_main(uint3 dispatch_thread : SV_DispatchThreadID) {
    uint decision;
    bool optional_text_mask;
    bool receipt_valid = NearIdenticalReceiptValid(
        decision, optional_text_mask);
    bool force_exact_publication =
        near_identical_request_flags == NEAR_IDENTICAL_REQUEST_FORCE_INFER &&
        NearIdenticalPublicationConstantsValid() &&
        near_identical_expected_work != 0u;
    bool run_infer = receipt_valid &&
        decision == NEAR_IDENTICAL_DECISION_INFER &&
        NearIdenticalDepthConstantsValid();
    bool run_reuse = receipt_valid &&
        decision == NEAR_IDENTICAL_DECISION_REUSE &&
        NearIdenticalDepthConstantsValid();
    bool run_observation = near_identical_expected_work != 0u &&
        (run_infer || run_reuse || force_exact_publication);
    bool run_optional = run_observation &&
        near_identical_expected_work == NEAR_IDENTICAL_WORK_OPTIONAL_TEXT_MASK &&
        receipt_valid && optional_text_mask;
    bool run_record = run_observation && !run_optional;
    // Reserved: zero for a reused, an inferred and a forced root alike.
    NearIdenticalDecision.Store4(
        NEAR_IDENTICAL_RESERVED_176_OFFSET, uint4(0u, 0u, 0u, 0u));
    NearIdenticalDecision.Store4(
        NEAR_IDENTICAL_RESERVED_192_OFFSET, uint4(0u, 0u, 0u, 0u));
    NearIdenticalWriteDispatchArgs(
        NEAR_IDENTICAL_OPTIONAL_ONE_OFFSET,
        run_optional ? 1u : 0u,
        1u,
        1u);
    NearIdenticalWriteDispatchArgs(
        NEAR_IDENTICAL_SUBTITLE_RECORD_ONE_OFFSET,
        run_record ? 1u : 0u,
        1u,
        1u);
    NearIdenticalWriteDispatchArgs(
        NEAR_IDENTICAL_OBSERVATION_ONE_OFFSET,
        run_observation ? 1u : 0u,
        1u,
        1u);

    // A force-infer root runs every depth postprocess stage with host-authored direct dispatches.
    // Only an opaque GPU-undecided root may replace these records with receipt-gated arguments.
    if (near_identical_request_flags == NEAR_IDENTICAL_REQUEST_AUTHORIZED) {
        // The depth textures are rotated before these arguments are consumed. A malformed opaque
        // receipt cannot authorize current inference state, but it must still restore the retained
        // normalized field into the new target. This bounded hold advances no inference, scene,
        // history, text mask, plane, or ownership state.
        bool hold_previous_depth = !run_infer;
        NearIdenticalWriteDispatchArgs(
            NEAR_IDENTICAL_INFER_REDUCE_OFFSET,
            run_infer ? near_identical_reduce_groups : 0u,
            1u,
            1u);
        NearIdenticalWriteDispatchArgs(
            NEAR_IDENTICAL_INFER_ONE_OFFSET, run_infer ? 1u : 0u, 1u, 1u);
        NearIdenticalWriteDispatchArgs(
            NEAR_IDENTICAL_INFER_GRID16_OFFSET,
            run_infer ? (near_identical_geometry_width + 15u) / 16u : 0u,
            run_infer ? (near_identical_geometry_height + 15u) / 16u : 1u,
            1u);
        // Each limiter group owns V2_LIMITER_GROUP_LINES adjacent columns or rows.
        NearIdenticalWriteDispatchArgs(
            NEAR_IDENTICAL_INFER_COLUMNS_OFFSET,
            run_infer ? (near_identical_geometry_width + V2_LIMITER_GROUP_LINES - 1u) /
                V2_LIMITER_GROUP_LINES : 0u,
            1u,
            1u);
        NearIdenticalWriteDispatchArgs(
            NEAR_IDENTICAL_INFER_ROWS_OFFSET,
            run_infer ? (near_identical_geometry_height + V2_LIMITER_GROUP_LINES - 1u) /
                V2_LIMITER_GROUP_LINES : 0u,
            1u,
            1u);
        NearIdenticalWriteDispatchArgs(
            NEAR_IDENTICAL_REUSE_GRID16_OFFSET,
            hold_previous_depth ? NearIdenticalTileAxisGroups(target_w) : 0u,
            hold_previous_depth ? NearIdenticalTileAxisGroups(target_h) : 1u,
            1u);
    }
    DeviceMemoryBarrier();
}

[numthreads(16, 16, 1)]
void reuse_depth_main(uint3 dispatch_thread : SV_DispatchThreadID) {
    if (dispatch_thread.x < target_w && dispatch_thread.y < target_h) {
        NearIdenticalReuseDepthOutput[dispatch_thread.xy] =
            NearIdenticalPreviousDepth[dispatch_thread.xy];
    }
}
