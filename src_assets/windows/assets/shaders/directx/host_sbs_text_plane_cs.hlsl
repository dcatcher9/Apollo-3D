// SPDX-License-Identifier: GPL-3.0-only
// The subtitle protection of one completed observation, from the text mask alone.
//
// There are no lines and no rectangles here. The text mask marks the pixels that are text;
// every marked pixel is protected. The mask is the mask network's over the picture's bottom
// band (host_sbs_text_mask_cs.hlsl), or one the host is given for the rows its text is in
// (host_sbs_text_given_mask_cs.hlsl); nothing here depends on which. What this file adds is the
// one number the protection needs, the plane the text is held at, and the records that tie the
// mask to its observation:
//
//   begin_main    one thread, every completion. Reads the root: a held root changes nothing;
//                 otherwise it says whether the mask network ran for this observation, arms the
//                 mask and count passes (or leaves them unarmed), clears the counts and writes
//                 the observation's identity. An observation is of one frame's text. Its depth
//                 is either inferred for the same frame or kept from an earlier one; then the
//                 identity names the clock of the depth it was made against.
//   count_main    every band pixel, armed by begin_main. For each protected pixel, the scene's
//                 parallax under it names the first plane level that clears it; the level's
//                 bucket is counted.
//   resolve_main  one thread, every observation that is not held. Applies the shared plane rule
//                 (include/text_plane_rule.hlsl) to the counts, follows the plane over time,
//                 and writes the plane state and the condition the draw reads.
#include "include/depth_constants.hlsl"
#include "include/depth_coordinate_v2.hlsl"
#include "include/sbs_adaptive_state_contract.generated.hlsl"
#include "include/text_plane_rule.hlsl"
#include "include/host_sbs_text_protection_layout.hlsl"

StructuredBuffer<uint4> GeometryState : register(t0);
StructuredBuffer<float4> DepthHealth : register(t1);
Texture2D<float> BaseField : register(t2);
Texture2D<uint> TextMatte : register(t3);     // the band at native size: 1 text, 2 logo only, 0 none
ByteAddressBuffer ActualRoot : register(t4);  // the conditional root of this completion

// Step: [0] state, [4] reason, [8] 1 when the depth of this observation is a kept one;
// [16] the mask pass's groups, [32] the count pass's groups.
RWByteAddressBuffer Step : register(u0);
RWStructuredBuffer<uint> PlaneCounts : register(u1);
RWStructuredBuffer<uint> PlaneState : register(u2);
RWStructuredBuffer<uint> Identity : register(u3);
RWStructuredBuffer<uint> ConditionOut : register(u4);
// The count pass's own: the previous observation's matte, TEXT_LAST_MATTE_ROW_WORDS words a band
// row, each the 16 pixels of one count group's row in its low bits, then the band it is of
// (TEXT_LAST_MATTE_KEY), which begin_main keeps.
RWStructuredBuffer<uint> LastMatte : register(u5);

cbuffer TextPlaneConstants : register(b2) {
    uint4 plane_field;       // field width, height, 0, 0
    uint4 plane_source;      // source width, height, 0, input-domain reset
    uint4 plane_frame;       // source frame lo/hi, analysis generation lo/hi
    uint4 plane_content;     // the picture's cells in the field, half open
    uint4 plane_observation; // source time lo/hi, transaction token lo/hi
    uint4 plane_request;     // postprocess mode, expected work, 1 when the mask can be used, the mask's source
    uint4 plane_rows;        // a given mask's first row and row count in the analysed picture, 0, 0
};

static const uint ADAPTIVE = V2_SUBTITLE_PLANE_ADAPTIVE_OFFSET;
static const uint ADAPTIVE_CAPPED = 4u;
static const uint ADAPTIVE_CLOCK = 8u;
// Survives an observation without a mask, unlike the present word: a clock rearm is not new text.
static const uint ADAPTIVE_PRESENTED = V2_SUBTITLE_PLANE_ADAPTIVE_PRESENTED_FLAG;
static const uint MAX_SOURCE_EXTENT = V2_TEXT_BAND_MAX_EXTENT;

bool FiniteFloat(float value) {
    return (asuint(value) & 0x7f800000u) != 0x7f800000u;
}

bool PolicyValid() {
    return V2JointPlaneConstantsValid() &&
        FiniteFloat(v2_requested_gain) && v2_requested_gain > 0.0f &&
        all(uint2(v2_joint_observation_timestamp_low,
                  v2_joint_observation_timestamp_high) == plane_observation.xy);
}

// The rows the mask covers: every row of the picture, as the mask network reads it, or the rows
// a given mask says its text is in.
bool Band(out uint top, out uint height) {
    if (plane_request.w == TEXT_SOURCE_GIVEN) {
        top = plane_rows.x;
        height = plane_rows.y;
        return height != 0u && top <= plane_source.y && height <= plane_source.y - top &&
            plane_rows.z == 0u && plane_rows.w == 0u;
    }
    return V2TextMaskComputeCrop(plane_source.x, plane_source.y, top, height) && height != 0u;
}

// The observation's source and field are what the scene was made for. This is enough to name
// the observation in the plane state.
bool SourceValid() {
    return PolicyValid() && plane_source.z == 0u && plane_source.w <= 1u &&
        plane_source.x != 0u && plane_source.y != 0u && plane_source.x <= MAX_SOURCE_EXTENT &&
        plane_source.y <= MAX_SOURCE_EXTENT &&
        plane_field.x != 0u && plane_field.y != 0u &&
        plane_field.x <= 0xffffu && plane_field.y <= 0xffffu &&
        plane_field.z == 0u && plane_field.w == 0u &&
        target_w == plane_field.x && target_h == plane_field.y &&
        plane_content.x < plane_content.z && plane_content.y < plane_content.w &&
        plane_content.z <= plane_field.x && plane_content.w <= plane_field.y &&
        all(plane_content == DepthAnalysisContentCells()) &&
        any(plane_frame.xy != 0u) && any(plane_observation.xy != 0u) &&
        plane_request.z <= 1u && plane_request.w <= TEXT_SOURCE_GIVEN;
}

// The picture also has a band and the field is one the contract lists: only then can text be
// held at a plane.
bool GeometryValid() {
    uint top, height;
    return SourceValid() && any(plane_observation.zw != 0u) &&
        V2TextMaskFieldIsCalibrated(plane_field.x, plane_field.y) && Band(top, height);
}

// The root is this completion's own. It ran the depth, or with `kept` it kept the depth of an
// earlier frame, and with `network` it ran the mask network. The host sends mode 1 (the GPU
// decided) or 2 (forced); only the GPU can decide to keep. Asked work 1 is the mask network;
// work 2 is an observation without it, whose root carries no network marker.
bool RootCurrent(out bool network, out bool kept) {
    uint mode = plane_request.x, expected = plane_request.y;
    uint2 token = plane_observation.zw, cookie = token ^ uint2(0xa3756c91u, 0x5c8a936eu);
    uint decision = ActualRoot.Load(0u);
    uint marker = ActualRoot.Load(28u);
    network = marker == 0x52434f4fu;
    kept = decision == 0u;
    if ((mode != 1u && mode != 2u) || expected > 2u || decision > 1u || (kept && mode != 1u) ||
        (marker != 0u && (!network || expected != 1u))) return false;
    if (any(ActualRoot.Load4(0u) != uint4(decision, decision ^ 0xd1ec15a5u ^ marker, token)) ||
        any(ActualRoot.Load4(16u) != uint4(cookie, 0x47524243u, marker)) ||
        any(ActualRoot.Load4(32u) != uint4(token, cookie)) ||
        any(ActualRoot.Load4(48u) != uint4(0x54535152u, expected, expected != 0u ? (expected ^ 0x6f435257u) : 0u, 0u)))
        return false;
    uint4 head = uint4(1u, 1u, 1u, 0u);
    uint4 inferred = mode == 2u ? uint4(0u, 0u, 0u, 0u) : kept ? uint4(0u, 1u, 1u, 0u) : head;
    return all(ActualRoot.Load4(80u) == inferred) &&
        all(ActualRoot.Load4(240u) == head) &&
        all(ActualRoot.Load4(network ? 208u : 224u) == head);
}

// The clock of the scene state in force: the observation the kept depth was inferred for.
uint2 SceneClock() {
    return GeometryState[V2_STATE_VECTOR_GAIN_LAST_OBSERVATION_LOW].xy;
}

uint IdentityWord(uint word, bool current, bool kept, uint band_top, uint band_height) {
    if (word == 0u) return V2_TEXT_IDENTITY_SCHEMA;
    if (word == 1u) return V2_TEXT_IDENTITY_TAG;
    if (word == 2u) return current ? 1u : 0u;
    if (word >= 4u && word < 8u) return plane_frame[word - 4u];
    if (word == 8u) return plane_source.x;
    if (word == 9u) return plane_source.y;
    if (word == 10u) return band_top;
    if (word == 11u) return band_height;
    if (word == 12u) return plane_field.x;
    if (word == 13u) return plane_field.y;
    if (word >= 16u && word < 20u) return plane_content[word - 16u];
    // The draw binds the mask to the scene by this clock. A kept depth has its own.
    if (word == 20u) return kept ? SceneClock().x : plane_observation.x;
    if (word == 21u) return kept ? SceneClock().y : plane_observation.y;
    if (word == 22u) return V2_TEXT_IDENTITY_RECIPE;
    if (word == V2_TEXT_IDENTITY_MATTE_VALID_WORD) return current ? 1u : 0u;
    return 0u;
}

[numthreads(1, 1, 1)]
void begin_main() {
    Step.Store4(TEXT_STEP_MASK_ARGUMENTS, uint4(0u, 0u, 0u, 0u));
    Step.Store4(TEXT_STEP_COUNT_ARGUMENTS, uint4(0u, 0u, 0u, 0u));
    // A held root publishes nothing new: state, identity and counts stay the previous
    // observation's, and no pass is armed.
    if (any(ActualRoot.Load3(240u) == 0u)) return;

    uint band_top = 0u, band_height = 0u;
    bool network = false, kept = false;
    bool geometry = GeometryValid() && Band(band_top, band_height);
    bool root = geometry && RootCurrent(network, kept);
    // A given mask was made when the frame was submitted and needs no network; the network's
    // mask needs the network to have run for this root.
    bool given = plane_request.w == TEXT_SOURCE_GIVEN;
    bool source = given ? !network : network;
    bool current = root && source && plane_request.z == 1u;
    kept = root && kept;
    Step.Store4(0u, uint4(current ? TEXT_STEP_CURRENT : TEXT_STEP_UNAVAILABLE,
                          !geometry ? 1u : !root ? 2u : !source ? 3u : !current ? 4u : 0u,
                          kept ? 1u : 0u, 0u));
    [loop]
    for (uint word = 0u; word < TEXT_COUNT_WORDS; ++word) PlaneCounts[word] = 0u;
    [loop]
    for (uint identity = 0u; identity < V2_TEXT_IDENTITY_WORD_COUNT; ++identity)
        Identity[identity] = IdentityWord(identity, current, kept, band_top, band_height);
    if (!current) return;
    // The kept matte counts only when it is of this band; else the count pass reads none of it,
    // and from now on the record is of this band.
    uint4 key = uint4(plane_source.x, band_top, band_height, plane_request.w + 1u);
    uint4 last = uint4(LastMatte[TEXT_LAST_MATTE_KEY], LastMatte[TEXT_LAST_MATTE_KEY + 1u],
                       LastMatte[TEXT_LAST_MATTE_KEY + 2u], LastMatte[TEXT_LAST_MATTE_KEY + 3u]);
    if (any(last != key)) {
        PlaneCounts[TEXT_COUNT_FRESH] = 1u;
        [unroll]
        for (uint k = 0u; k < 4u; ++k) LastMatte[TEXT_LAST_MATTE_KEY + k] = key[k];
    }
    if (!given)
        Step.Store4(TEXT_STEP_MASK_ARGUMENTS, uint4((plane_source.x + TEXT_MASK_TILE - 1u) / TEXT_MASK_TILE,
                                                    (band_height + TEXT_MASK_TILE - 1u) / TEXT_MASK_TILE, 1u, 0u));
    Step.Store4(TEXT_STEP_COUNT_ARGUMENTS, uint4((plane_source.x + TEXT_COUNT_TILE - 1u) / TEXT_COUNT_TILE,
                                                 (band_height + TEXT_COUNT_TILE - 1u) / TEXT_COUNT_TILE, 1u, 0u));
}

float PlaneLimit() {
    return V2DisplayBudget();
}

uint LastLevel() {
    return TextPlaneLastLevel(plane_source.x);
}

groupshared uint GroupCovered;
groupshared uint GroupInvalid;
groupshared uint GroupLogo;
groupshared uint GroupLogoInvalid;
groupshared uint GroupSame;
groupshared uint GroupKept;
groupshared uint GroupPreviousCount;
groupshared uint GroupLogoSame;
groupshared uint GroupLogoKept;
groupshared uint GroupLogoPreviousCount;
groupshared uint GroupRows[TEXT_COUNT_TILE];
groupshared uint GroupPrevious[TEXT_COUNT_TILE];

// The pixels of a tile row and their neighbours along the row, the text's (low 16 bits) and the
// logo's (high 16 bits) each in its own half.
uint Widen(uint row) {
    return row | ((row << 1u) & 0xfffefffeu) | ((row >> 1u) & 0x7fff7fffu);
}

// One group counts the protected pixels of its tile. A pixel's sample of the scene is the
// field cell its centre falls in. The group also keeps its tile of the matte for the next
// observation, one word a row, and counts both ways, text against text and logo against logo: its
// pixels that lie within a pixel of one of the previous matte, and the previous matte's pixels that
// lie within a pixel of one of its own (inside the tile: its edges see no neighbour across). Each
// word is one group's alone, so it is read and replaced without a race.
[numthreads(TEXT_COUNT_TILE, TEXT_COUNT_TILE, 1)]
void count_main(uint3 id : SV_DispatchThreadID, uint3 local : SV_GroupThreadID, uint3 group : SV_GroupID,
                uint lane : SV_GroupIndex) {
    if (lane == 0u) {
        GroupCovered = 0u;
        GroupInvalid = 0u;
        GroupLogo = 0u;
        GroupLogoInvalid = 0u;
        GroupSame = 0u;
        GroupKept = 0u;
        GroupPreviousCount = 0u;
        GroupLogoSame = 0u;
        GroupLogoKept = 0u;
        GroupLogoPreviousCount = 0u;
    }
    if (lane < TEXT_COUNT_TILE) GroupRows[lane] = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint band_top, band_height;
    uint matte_width, matte_height;
    TextMatte.GetDimensions(matte_width, matte_height);
    bool valid = Band(band_top, band_height) &&
        matte_width == plane_source.x && matte_height == band_height;
    uint value = valid && id.x < matte_width && id.y < matte_height ? TextMatte.Load(int3(id.xy, 0)) : 0u;
    bool marked = value == TEXT_MATTE_TEXT || value == TEXT_MATTE_LOGO;
    // Text pixels choose the plane; a pixel only a logo protects is counted apart, for an observation
    // with no text.
    bool text = value == TEXT_MATTE_TEXT;
    if (marked) InterlockedOr(GroupRows[local.y], 1u << (local.x + (text ? 0u : 16u)));
    if (marked) {
        uint2 extent = plane_content.zw - plane_content.xy;
        uint2 cell = plane_content.xy + min(
            uint2(((2u * id.x + 1u) * extent.x) / (2u * plane_source.x),
                  ((2u * (band_top + id.y) + 1u) * extent.y) / (2u * plane_source.y)),
            extent - 1u);
        float base = BaseField.Load(int3(cell, 0));
        if (text) InterlockedAdd(GroupCovered, 1u);
        else InterlockedAdd(GroupLogo, 1u);
        if (FiniteFloat(base) && abs(base) <= v2_direct_container_limit) {
            precise float desired = base + TextPlaneClearance(plane_source.x);
            uint bucket = TextPlaneFirstClearLevel(desired, PlaneLimit(), LastLevel(), plane_source.x);
            InterlockedAdd(PlaneCounts[(text ? 2u : TEXT_COUNT_LOGO + 2u) + bucket], 1u);
        } else if (text) {
            InterlockedAdd(GroupInvalid, 1u);
        } else {
            InterlockedAdd(GroupLogoInvalid, 1u);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    // The tile's rows of the previous matte (none when it is of another band), then one thread a
    // row replaces its row's word with this matte's.
    uint first_row = group.y * TEXT_COUNT_TILE;
    bool kept = valid && PlaneCounts[TEXT_COUNT_FRESH] == 0u && group.x < TEXT_LAST_MATTE_ROW_WORDS;
    if (lane < TEXT_COUNT_TILE)
        GroupPrevious[lane] = kept && first_row + lane < matte_height ?
            LastMatte[(first_row + lane) * TEXT_LAST_MATTE_ROW_WORDS + group.x] : 0u;
    GroupMemoryBarrierWithGroupSync();
    if (valid && local.x == 0u && id.y < matte_height && group.x < TEXT_LAST_MATTE_ROW_WORDS) {
        uint now = GroupRows[local.y];
        uint before = GroupPrevious[local.y];
        uint near_before = Widen(before);
        uint near_now = Widen(now);
        if (local.y > 0u) {
            near_before |= Widen(GroupPrevious[local.y - 1u]);
            near_now |= Widen(GroupRows[local.y - 1u]);
        }
        if (local.y + 1u < TEXT_COUNT_TILE) {
            near_before |= Widen(GroupPrevious[local.y + 1u]);
            near_now |= Widen(GroupRows[local.y + 1u]);
        }
        uint same = near_before & now;
        uint kept_before = near_now & before;
        LastMatte[id.y * TEXT_LAST_MATTE_ROW_WORDS + group.x] = now;
        if ((same & 0xffffu) != 0u) InterlockedAdd(GroupSame, countbits(same & 0xffffu));
        if ((kept_before & 0xffffu) != 0u) InterlockedAdd(GroupKept, countbits(kept_before & 0xffffu));
        if ((before & 0xffffu) != 0u) InterlockedAdd(GroupPreviousCount, countbits(before & 0xffffu));
        if ((same >> 16u) != 0u) InterlockedAdd(GroupLogoSame, countbits(same >> 16u));
        if ((kept_before >> 16u) != 0u) InterlockedAdd(GroupLogoKept, countbits(kept_before >> 16u));
        if ((before >> 16u) != 0u) InterlockedAdd(GroupLogoPreviousCount, countbits(before >> 16u));
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0u) {
        if (GroupCovered != 0u) InterlockedAdd(PlaneCounts[0u], GroupCovered);
        if (GroupInvalid != 0u) InterlockedAdd(PlaneCounts[1u], GroupInvalid);
        if (GroupLogo != 0u) InterlockedAdd(PlaneCounts[TEXT_COUNT_LOGO], GroupLogo);
        if (GroupLogoInvalid != 0u) InterlockedAdd(PlaneCounts[TEXT_COUNT_LOGO + 1u], GroupLogoInvalid);
        if (GroupSame != 0u) InterlockedAdd(PlaneCounts[TEXT_COUNT_SAME], GroupSame);
        if (GroupKept != 0u) InterlockedAdd(PlaneCounts[TEXT_COUNT_KEPT], GroupKept);
        if (GroupPreviousCount != 0u) InterlockedAdd(PlaneCounts[TEXT_COUNT_PREVIOUS], GroupPreviousCount);
        if (GroupLogoSame != 0u) InterlockedAdd(PlaneCounts[TEXT_COUNT_LOGO_SAME], GroupLogoSame);
        if (GroupLogoKept != 0u) InterlockedAdd(PlaneCounts[TEXT_COUNT_LOGO_KEPT], GroupLogoKept);
        if (GroupLogoPreviousCount != 0u)
            InterlockedAdd(PlaneCounts[TEXT_COUNT_LOGO_PREVIOUS], GroupLogoPreviousCount);
    }
}

// ---- The plane over time ------------------------------------------------------------------
//
// PlaneState keeps its 40 words: [0] schema, [1] tag, [2] 1 when this observation's mask and
// depth are both usable, [3] 1 when a pixel is protected, the observation's identity in
// [4..19], zero in [20..23], and from [24] the following state: [24] 1 once in use, [25] flags,
// [26] the goal in four-pixel steps, [27] the plane applied, [28..29] the clock it was applied
// at, [36] the bound, [37] the protected pixels that choose the plane (the text's, or a logo's when
// there is no text), [38] those no level clears, [39] those without a usable sample.

static uint Previous[V2_SUBTITLE_PLANE_STATE_WORD_COUNT];
static uint Current[V2_SUBTITLE_PLANE_STATE_WORD_COUNT];

uint PictureArea() {
    return plane_source.x * plane_source.y;
}

bool TailValid(uint state[V2_SUBTITLE_PLANE_STATE_WORD_COUNT]) {
    bool all_zero = true;
    [unroll]
    for (uint word = 0u; word < V2_SUBTITLE_PLANE_ADAPTIVE_WORD_COUNT; ++word)
        all_zero = all_zero && state[ADAPTIVE + word] == 0u;
    if (all_zero) return state[V2_SUBTITLE_PLANE_CURRENT_SLOT_MASK_WORD] == 0u;
    uint flags = state[ADAPTIVE + 1u];
    uint2 clock = uint2(state[ADAPTIVE + 4u], state[ADAPTIVE + 5u]);
    float applied = asfloat(state[ADAPTIVE + 3u]);
    float limit = asfloat(state[ADAPTIVE + 12u]);
    uint covered = state[ADAPTIVE + 13u];
    return state[ADAPTIVE] == 1u && (flags & ~V2_SUBTITLE_PLANE_ADAPTIVE_KNOWN_FLAGS) == 0u &&
        state[ADAPTIVE + 6u] == 0u && state[ADAPTIVE + 7u] == 0u &&
        state[ADAPTIVE + 8u] == 0u && state[ADAPTIVE + 9u] == 0u &&
        state[ADAPTIVE + 10u] == 0u && state[ADAPTIVE + 11u] == 0u &&
        state[ADAPTIVE + 2u] <= (plane_source.x + 99u) / 100u &&
        FiniteFloat(applied) && FiniteFloat(limit) && applied >= 0.0f &&
        limit == PlaneLimit() && applied <= limit &&
        (((flags & ADAPTIVE_CLOCK) != 0u) == any(clock != 0u)) &&
        covered <= PictureArea() && state[ADAPTIVE + 14u] <= covered &&
        (((flags & ADAPTIVE_CAPPED) != 0u) ==
          (state[ADAPTIVE + 14u] * 5u > covered || state[ADAPTIVE + 14u] * 50u > PictureArea())) &&
        state[ADAPTIVE + 15u] <= covered;
}

bool HeaderValid(uint state[V2_SUBTITLE_PLANE_STATE_WORD_COUNT], bool exact_frame) {
    uint flags = state[V2_SUBTITLE_PLANE_FLAGS_WORD];
    uint present = state[V2_SUBTITLE_PLANE_CURRENT_SLOT_MASK_WORD];
    if (state[0u] != V2_SUBTITLE_PLANE_STATE_SCHEMA || state[1u] != V2_SUBTITLE_PLANE_STATE_TAG ||
        (flags & ~V2_SUBTITLE_PLANE_CURRENT_VALID_FLAG) != 0u || present > 1u ||
        (flags == 0u && present != 0u)) return false;
    [unroll]
    for (uint word = V2_SUBTITLE_PLANE_IDENTITY_RESERVED_WORD;
         word < V2_SUBTITLE_PLANE_HEADER_WORD_COUNT; ++word)
        if (state[word] != 0u) return false;
    if (all(uint2(state[V2_SUBTITLE_PLANE_FRAME_OFFSET], state[V2_SUBTITLE_PLANE_FRAME_OFFSET + 1u]) == 0u))
        return false;
    [unroll]
    for (uint component = 0u; component < 2u; ++component) {
        if (state[V2_SUBTITLE_PLANE_ANALYSIS_GENERATION_OFFSET + component] != plane_frame[component + 2u] ||
            state[V2_SUBTITLE_PLANE_SOURCE_EXTENT_OFFSET + component] != plane_source[component] ||
            state[V2_SUBTITLE_PLANE_FIELD_EXTENT_OFFSET + component] != plane_field[component] ||
            // The two words after the field extent are reserved.
            state[V2_SUBTITLE_PLANE_FIELD_EXTENT_OFFSET + 2u + component] != 0u) return false;
        if (exact_frame &&
            (state[V2_SUBTITLE_PLANE_FRAME_OFFSET + component] != plane_frame[component] ||
             state[V2_SUBTITLE_PLANE_OBSERVATION_TIMESTAMP_OFFSET + component] != plane_observation[component]))
            return false;
    }
    [unroll]
    for (uint side = 0u; side < 4u; ++side)
        if (state[V2_SUBTITLE_PLANE_CONTENT_OFFSET + side] != plane_content[side]) return false;
    return TailValid(state);
}

// The scene's own state is usable for this observation: published for it, or with `kept` the
// state of the earlier observation whose depth is kept, which is never newer than this one.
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
    uint2 now = plane_observation.xy;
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

void Disarm(inout uint flags) {
    flags &= ~3u;
    [unroll]
    for (uint word = 6u; word < 12u; ++word) Current[ADAPTIVE + word] = 0u;
}

void DropClock(inout uint flags) {
    Disarm(flags);
    flags &= ~ADAPTIVE_CLOCK;
    Current[ADAPTIVE + 4u] = 0u;
    Current[ADAPTIVE + 5u] = 0u;
    Current[ADAPTIVE + 1u] = flags;
}

// `mask` says the mask of this observation is there; `scene` that its depth is usable.
// Returns whether a pixel is protected and the plane holds for it.
bool Follow(bool domain, bool mask, bool scene, bool distinct) {
    if (!distinct) return Current[V2_SUBTITLE_PLANE_CURRENT_SLOT_MASK_WORD] != 0u;
    if (!domain) {
        [unroll]
        for (uint word = 0u; word < V2_SUBTITLE_PLANE_ADAPTIVE_WORD_COUNT; ++word)
            Current[ADAPTIVE + word] = 0u;
        return false;
    }
    Current[ADAPTIVE] = 1u;
    float limit = PlaneLimit();
    float applied = min(asfloat(Current[ADAPTIVE + 3u]), limit);
    uint flags = Current[ADAPTIVE + 1u];
    if (asfloat(Current[ADAPTIVE + 12u]) != limit) Disarm(flags);
    Current[ADAPTIVE + 12u] = asuint(limit);
    Current[ADAPTIVE + 3u] = asuint(applied);
    if (!scene || !mask) {
        // Without the scene or without the mask there is nothing to measure: the plane and
        // its goal are kept, the clock is not, so the next usable observation only rearms it.
        DropClock(flags);
        return false;
    }

    // Bucket k names the first level that clears a sample; only the buckets above a level
    // are behind the scene at it. The bucket above the last level is cleared by none. The text's
    // samples choose the plane; a logo's only when there is no text (owner, 2 December 2026).
    uint last = LastLevel();
    uint vote = PlaneCounts[0u] != 0u ? 0u : TEXT_COUNT_LOGO;
    uint covered = PlaneCounts[vote];
    uint invalid = PlaneCounts[vote + 1u];
    uint conflicts = invalid + PlaneCounts[vote + 3u + last];
    uint behind_at_last = conflicts;
    uint required = last;
    bool found = TextPlaneWithinBudget(conflicts, covered, PictureArea());
    [loop]
    for (int level = (int)last - 1; level >= 0; --level) {
        conflicts += PlaneCounts[vote + 3u + (uint)level];
        if (TextPlaneWithinBudget(conflicts, covered, PictureArea())) {
            required = (uint)level;
            found = true;
        } else {
            break;
        }
    }
    flags = found ? flags & ~ADAPTIVE_CAPPED : flags | ADAPTIVE_CAPPED;
    Current[ADAPTIVE + 13u] = covered;
    Current[ADAPTIVE + 14u] = behind_at_last;
    Current[ADAPTIVE + 15u] = invalid;
    uint2 now = plane_observation.xy;
    uint2 last_clock = uint2(Current[ADAPTIVE + 4u], Current[ADAPTIVE + 5u]);
    bool have_clock = (flags & ADAPTIVE_CLOCK) != 0u;
    if (covered == 0u) {
        // Nothing is protected: the plane goes now, and does not enter the next text.
        Disarm(flags);
        flags &= ~(ADAPTIVE_CAPPED | ADAPTIVE_PRESENTED | ADAPTIVE_CLOCK);
        bool accept = any(now != 0u) && (!have_clock || V2ClockAfter(now, last_clock));
        Current[ADAPTIVE + 2u] = 0u;
        Current[ADAPTIVE + 3u] = 0u;
        Current[ADAPTIVE + 4u] = accept ? now.x : 0u;
        Current[ADAPTIVE + 5u] = accept ? now.y : 0u;
        Current[ADAPTIVE + 1u] = accept ? flags | ADAPTIVE_CLOCK : flags;
        Current[ADAPTIVE + 13u] = 0u;
        Current[ADAPTIVE + 14u] = 0u;
        Current[ADAPTIVE + 15u] = 0u;
        return false;
    }
    if (invalid != 0u) {
        // A protected pixel lies over a sample that is not a number: nothing is held from this
        // observation. The plane is kept, and the next usable observation only rearms the clock.
        DropClock(flags);
        return false;
    }

    // No frame count stands in for a missing clock. Without one the text stays at the plane it
    // has, text that appears still takes its goal, and the next clock only rearms the follow.
    bool timed = any(now != 0u) && (!have_clock || V2ClockAfter(now, last_clock));
    Disarm(flags);
    precise float goal = TextPlaneLevel(required, last, plane_source.x, limit);
    // A new line, both ways: under TEXT_SAME_LINE_TENTHS of its text pixels lie within a pixel of a
    // text pixel of the previous observation, or of the previous observation's within a pixel of one
    // of its own (the count pass's record of the previous matte; none of it when it is of another
    // band). The text is compared with the text, as it alone chooses the plane, so a corner logo that
    // stays does not hide a change of line; only when neither observation has text is the logo's.
    bool by_text = PlaneCounts[0u] != 0u || PlaneCounts[TEXT_COUNT_PREVIOUS] != 0u;
    uint now_pixels = by_text ? PlaneCounts[0u] : PlaneCounts[TEXT_COUNT_LOGO];
    uint same = PlaneCounts[by_text ? TEXT_COUNT_SAME : TEXT_COUNT_LOGO_SAME];
    uint kept = PlaneCounts[by_text ? TEXT_COUNT_KEPT : TEXT_COUNT_LOGO_KEPT];
    uint previous = PlaneCounts[by_text ? TEXT_COUNT_PREVIOUS : TEXT_COUNT_LOGO_PREVIOUS];
    bool new_line = same * 10u < now_pixels * TEXT_SAME_LINE_TENTHS ||
        kept * 10u < previous * TEXT_SAME_LINE_TENTHS;
    if ((flags & ADAPTIVE_PRESENTED) == 0u || new_line) {
        // Text that appears, or a new line, takes its goal at once.
        applied = goal;
    } else if (have_clock && timed) {
        uint2 elapsed = V2ClockSubtract(now, last_clock);
        precise float cap = TextPlaneLongestTick();
        precise float seconds = elapsed.y != 0u ? cap : min((float)elapsed.x * 1.0e-6f, cap);
        applied = TextPlaneFollow(applied, goal, seconds, plane_source.x);
    }
    flags = timed ? flags | ADAPTIVE_CLOCK : flags & ~ADAPTIVE_CLOCK;
    Current[ADAPTIVE + 2u] = (required + 3u) / 4u;
    Current[ADAPTIVE + 4u] = timed ? now.x : 0u;
    Current[ADAPTIVE + 5u] = timed ? now.y : 0u;
    Current[ADAPTIVE + 1u] = flags | ADAPTIVE_PRESENTED;
    Current[ADAPTIVE + 3u] = asuint(applied);
    return true;
}

[numthreads(1, 1, 1)]
void resolve_main() {
    [loop]
    for (uint word = 0u; word < V2_SUBTITLE_PLANE_STATE_WORD_COUNT; ++word) Previous[word] = PlaneState[word];
    uint band_top = 0u, band_height = 0u;
    bool domain = GeometryValid() && Band(band_top, band_height);
    bool health = asuint(SBS_STATE_CONTRACT_TAG_BITS(
        DepthHealth[SBS_STATE_VECTOR_CONTRACT_TAG_BITS])) == SBS_ADAPTIVE_STATE_CONTRACT_TAG;
    bool old_valid = domain && HeaderValid(Previous, false);
    bool reset = !old_valid || plane_source.w != 0u || Previous[ADAPTIVE] != 1u;
    bool distinct = reset ||
        Previous[V2_SUBTITLE_PLANE_FRAME_OFFSET] != plane_frame.x ||
        Previous[V2_SUBTITLE_PLANE_FRAME_OFFSET + 1u] != plane_frame.y;
    bool mask = domain && Step.Load(0u) == TEXT_STEP_CURRENT;
    bool scene = domain && health && SceneReady(Step.Load(8u) == 1u);

    [unroll]
    for (uint clear = 0u; clear < V2_SUBTITLE_PLANE_STATE_WORD_COUNT; ++clear) Current[clear] = 0u;
    Current[0u] = V2_SUBTITLE_PLANE_STATE_SCHEMA;
    Current[1u] = V2_SUBTITLE_PLANE_STATE_TAG;
    Current[V2_SUBTITLE_PLANE_FLAGS_WORD] = mask && scene ? V2_SUBTITLE_PLANE_CURRENT_VALID_FLAG : 0u;
    if (SourceValid()) {
        [unroll]
        for (uint component = 0u; component < 2u; ++component) {
            Current[V2_SUBTITLE_PLANE_FRAME_OFFSET + component] = plane_frame[component];
            Current[V2_SUBTITLE_PLANE_ANALYSIS_GENERATION_OFFSET + component] = plane_frame[component + 2u];
            Current[V2_SUBTITLE_PLANE_OBSERVATION_TIMESTAMP_OFFSET + component] = plane_observation[component];
            Current[V2_SUBTITLE_PLANE_SOURCE_EXTENT_OFFSET + component] = plane_source[component];
            Current[V2_SUBTITLE_PLANE_FIELD_EXTENT_OFFSET + component] = plane_field[component];
        }
        [unroll]
        for (uint side = 0u; side < 4u; ++side)
            Current[V2_SUBTITLE_PLANE_CONTENT_OFFSET + side] = plane_content[side];
    }
    [unroll]
    for (uint tail = 0u; tail < V2_SUBTITLE_PLANE_ADAPTIVE_WORD_COUNT; ++tail)
        Current[ADAPTIVE + tail] = reset ? 0u : Previous[ADAPTIVE + tail];
    // An observation met a second time keeps what the first time decided.
    if (!distinct) Current[V2_SUBTITLE_PLANE_CURRENT_SLOT_MASK_WORD] =
        mask && scene ? Previous[V2_SUBTITLE_PLANE_CURRENT_SLOT_MASK_WORD] : 0u;

    bool present = Follow(domain && health, mask, scene, distinct) && mask && scene;
    Current[V2_SUBTITLE_PLANE_CURRENT_SLOT_MASK_WORD] = present ? 1u : 0u;
    [loop]
    for (uint store = 0u; store < V2_SUBTITLE_PLANE_STATE_WORD_COUNT; ++store) PlaneState[store] = Current[store];

    float plane = present ? asfloat(Current[ADAPTIVE + 3u]) : 0.0f;
    bool active = present && FiniteFloat(plane) && plane >= 0.0f && plane <= v2_direct_container_limit;
    ConditionOut[0u] = V2_SUBTITLE_CONDITION_PARAM_SCHEMA;
    ConditionOut[1u] = V2_SUBTITLE_CONDITION_PARAM_TAG;
    ConditionOut[V2_SUBTITLE_CONDITION_PARAM_CURRENT_COUNT_WORD] = active ? 1u : 0u;
    ConditionOut[V2_SUBTITLE_CONDITION_PARAM_CURRENT_KIND_MASK_WORD] = 0u;
    ConditionOut[V2_SUBTITLE_CONDITION_PARAM_ACTIVE_WORD] = active ? V2_SUBTITLE_CONDITION_PARAM_FULLY_ACTIVE_VALUE : 0u;
    ConditionOut[V2_SUBTITLE_CONDITION_PARAM_TARGET_WORD] = active ? asuint(plane) : 0u;
}
