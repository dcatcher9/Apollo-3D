/**
 * @file tests/unit/platform/test_sbs_debug_dump_async.cpp
 * @brief Behavioral tests for Dump 3D publication lifetime and request ordering.
 */
// Boost.Asio must precede Windows headers included by the test and D3D helpers.
#include <src/stream.h>

#include "../../tests_common.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <src/generated/depth_coordinate_v2_contract.h>
#include <src/depth_coordinate_v2.h>
#include <src/host_sbs_gpu_trace.h>
#include <src/host_sbs_subtitle_plane.h>
#include <src/host_sbs_shader_cache.h>
#include <src/platform/windows/sbs_debug_dump.h>
#include <src/platform/windows/sbs_debug_dump_async.h>
#include <src/platform/windows/sbs_debug_dump_validate.h>
#include <src/prod_zipdepth_convex2x.h>

namespace {
  using namespace std::chrono_literals;
  namespace dump_detail = platf::sbs_debug::detail;
  namespace v2 = models::depth_coordinate_v2;
  namespace gpu_trace = models::host_sbs_gpu_trace;

  template<std::size_t WordCount>
  std::vector<std::uint8_t> word_bytes(const std::array<std::uint32_t, WordCount> &words) {
    std::vector<std::uint8_t> bytes(sizeof(words));
    std::memcpy(bytes.data(), words.data(), sizeof(words));
    return bytes;
  }

  bool plane_state_matches_frame(
    const models::host_sbs_subtitle_plane::words_t &plane,
    const platf::sbs_debug::frame &frame
  ) {
    return dump_detail::subtitle_plane_state_matches_frame(word_bytes(plane), frame);
  }

  platf::sbs_debug::frame subtitle_frame(
    const models::depth_tensor_content_rect_t content,
    const std::uint32_t source_width,
    const std::uint32_t source_height
  ) {
    platf::sbs_debug::frame frame;
    frame.model_width = 770;
    frame.model_height = 434;
    frame.raw_width = 770;
    frame.raw_height = 434;
    frame.field_width = 770;
    frame.field_height = 434;
    frame.field_content = content;
    frame.matched_frame_id = 41u;
    frame.matched_observation_timestamp_us = 1'000'000u + frame.matched_frame_id;
    frame.parallax_v2_requested_gain = v2::requested_gain_for_config(1.0f);
    frame.depth_input_region = {
      .source_width = 3840u,
      .source_height = 2160u,
      .left = 0u,
      .top = 0u,
      .right = source_width,
      .bottom = source_height,
      .tensor_content = content,
      .analysis_generation = 17u,
      .authority = models::depth_analysis_authority_e::foreground_client,
    };
    return frame;
  }

  platf::sbs_debug::frame gpu_trace_frame() {
    platf::sbs_debug::frame frame;
    frame.model_width = 770;
    frame.model_height = 434;
    frame.raw_width = 770;
    frame.raw_height = 434;
    frame.field_width = 770;
    frame.field_height = 434;
    frame.field_content = {0u, 0u, 770u, 434u};
    frame.matched_frame_id = 41u;
    frame.matched_observation_timestamp_us = 1'000'000u + frame.matched_frame_id;
    frame.parallax_v2_requested_gain = v2::requested_gain_for_config(1.0f);
    frame.color_space = models::input_color_space::srgb;
    frame.depth_input_region = {
      .source_width = 1920u,
      .source_height = 1080u,
      .left = 0u,
      .top = 0u,
      .right = 1920u,
      .bottom = 1080u,
      .tensor_content = {0u, 0u, 770u, 434u},
      .analysis_generation = 0u,
      .authority = models::depth_analysis_authority_e::full_source,
    };
    return frame;
  }

  models::host_sbs_subtitle_plane::words_t current_subtitle_plane(
    const platf::sbs_debug::frame &frame, const bool text_held,
    const bool current_valid = true, const float target = 0.001f
  ) {
    models::host_sbs_subtitle_plane::words_t words {};
    words[0u] = v2::subtitle_plane_state_schema;
    words[1u] = v2::subtitle_plane_state_tag;
    words[v2::subtitle_plane_flags_word] = current_valid ? v2::subtitle_plane_current_valid_flag : 0u;
    words[v2::subtitle_plane_current_slot_mask_word] = current_valid && text_held ? 1u : 0u;
    const auto put64 = [&words](const std::size_t index, const std::uint64_t value) {
      words[index] = static_cast<std::uint32_t>(value);
      words[index + 1u] = static_cast<std::uint32_t>(value >> 32u);
    };
    put64(v2::subtitle_plane_frame_offset, frame.matched_frame_id);
    put64(v2::subtitle_plane_analysis_generation_offset, frame.depth_input_region.analysis_generation);
    put64(v2::subtitle_plane_observation_timestamp_offset, frame.matched_observation_timestamp_us);
    words[v2::subtitle_plane_source_extent_offset] = frame.depth_input_region.width();
    words[v2::subtitle_plane_source_extent_offset + 1u] = frame.depth_input_region.height();
    words[v2::subtitle_plane_field_extent_offset] = static_cast<std::uint32_t>(frame.field_width);
    words[v2::subtitle_plane_field_extent_offset + 1u] = static_cast<std::uint32_t>(frame.field_height);
    // The two words after the field extent are reserved and stay zero.
    words[v2::subtitle_plane_content_offset] = frame.field_content.left;
    words[v2::subtitle_plane_content_offset + 1u] = frame.field_content.top;
    words[v2::subtitle_plane_content_offset + 2u] = frame.field_content.right;
    words[v2::subtitle_plane_content_offset + 3u] = frame.field_content.bottom;
    const auto a = v2::subtitle_plane_adaptive_offset;
    words[a] = 1u; words[a + 1u] = 8u;
    words[a + 3u] = std::bit_cast<std::uint32_t>(current_valid && !text_held ? 0.0f : target);
    put64(a + 4u, frame.matched_observation_timestamp_us);
    words[a + 12u] = std::bit_cast<std::uint32_t>(v2::display_budget());
    return words;
  }

  std::vector<std::uint8_t> canonical_gpu_trace_ring(
    const platf::sbs_debug::frame &frame,
    const gpu_trace::submission_class_e submission_class =
      gpu_trace::submission_class_e::force_infer,
    const cuda_conditional_graph::branch_e branch =
      cuda_conditional_graph::branch_e::infer,
    const bool label_authenticated_depth = true,
    const bool optional_child_present = true
  ) {
    std::vector<std::uint32_t> words(gpu_trace::ring_word_count, 0u);
    words[gpu_trace::word_index(gpu_trace::header_word_e::schema)] =
      gpu_trace::ring_schema;
    words[gpu_trace::word_index(gpu_trace::header_word_e::tag)] =
      gpu_trace::ring_tag;
    words[gpu_trace::word_index(gpu_trace::header_word_e::capacity)] =
      gpu_trace::capacity;
    words[gpu_trace::word_index(gpu_trace::header_word_e::record_words)] =
      gpu_trace::record_word_count;
    words[gpu_trace::word_index(gpu_trace::header_word_e::next_sequence_low)] = 2u;
    words[gpu_trace::word_index(gpu_trace::header_word_e::next_slot)] = 1u;
    words[gpu_trace::word_index(gpu_trace::header_word_e::committed_count)] = 1u;

    const auto base = gpu_trace::record_base(0u);
    const auto set = [&](const gpu_trace::record_word_e field, const std::uint32_t value) {
      words[base + gpu_trace::word_index(field)] = value;
    };
    constexpr std::uint64_t token = 0x1020304050607080ull;
    const auto request = cuda_conditional_graph::make_request(
      token, cuda_conditional_graph::work_flag_e::optional_text_mask
    );
    const auto proposal = cuda_conditional_graph::make_proposal(branch, token);
    const auto receipt = cuda_conditional_graph::resolve_proposal(
      proposal, request, optional_child_present
    );
    set(gpu_trace::record_word_e::schema, gpu_trace::ring_schema);
    set(gpu_trace::record_word_e::commit_tag, gpu_trace::record_tag);
    set(gpu_trace::record_word_e::sequence_low, 1u);
    set(gpu_trace::record_word_e::frame_low,
        static_cast<std::uint32_t>(frame.matched_frame_id));
    set(gpu_trace::record_word_e::frame_high,
        static_cast<std::uint32_t>(frame.matched_frame_id >> 32u));
    set(gpu_trace::record_word_e::analysis_generation_low,
        static_cast<std::uint32_t>(frame.depth_input_region.analysis_generation));
    set(gpu_trace::record_word_e::analysis_generation_high,
        static_cast<std::uint32_t>(frame.depth_input_region.analysis_generation >> 32u));
    const auto domain = models::near_identical_input_domain_tag(
      frame.depth_input_region,
      frame.color_space,
      static_cast<std::uint32_t>(frame.model_width),
      static_cast<std::uint32_t>(frame.model_height)
    );
    set(gpu_trace::record_word_e::domain_tag_low, static_cast<std::uint32_t>(domain));
    set(gpu_trace::record_word_e::domain_tag_high, static_cast<std::uint32_t>(domain >> 32u));
    set(gpu_trace::record_word_e::transaction_token_low,
        static_cast<std::uint32_t>(token));
    set(gpu_trace::record_word_e::transaction_token_high,
        static_cast<std::uint32_t>(token >> 32u));
    set(gpu_trace::record_word_e::submission_class,
        static_cast<std::uint32_t>(submission_class));
    const auto expected_depth =
      submission_class == gpu_trace::submission_class_e::force_infer &&
        branch == cuda_conditional_graph::branch_e::reuse ?
        gpu_trace::depth_disposition_e::invalid :
      branch == cuda_conditional_graph::branch_e::reuse ?
        gpu_trace::depth_disposition_e::reuse : gpu_trace::depth_disposition_e::infer;
    set(gpu_trace::record_word_e::depth_disposition,
        label_authenticated_depth ? static_cast<std::uint32_t>(expected_depth) :
                                    static_cast<std::uint32_t>(gpu_trace::depth_disposition_e::reuse));
    set(gpu_trace::record_word_e::expected_work,
        cuda_conditional_graph::work_flags_value(
          cuda_conditional_graph::work_flag_e::optional_text_mask));
    const bool branch_gated =
      submission_class == gpu_trace::submission_class_e::gpu_undecided;
    // The text of a frame is observed whether its depth was inferred or kept: a reuse carries
    // its own frame's plane state like an infer. A forced root that claims a reuse has no
    // authenticated receipt, so nothing proves the mask network's child for it.
    const bool receipt_authenticated =
      branch_gated || branch == cuda_conditional_graph::branch_e::infer;
    const bool subtitle_current = receipt_authenticated && optional_child_present;
    set(
      gpu_trace::record_word_e::subtitle_disposition,
      static_cast<std::uint32_t>(
        subtitle_current ? gpu_trace::subtitle_disposition_e::optional_text_mask :
                           gpu_trace::subtitle_disposition_e::abstention
      )
    );
    const auto flags =
      (branch_gated ? gpu_trace::subtitle_branch_gated :
                      gpu_trace::text_mask_record_submitted | gpu_trace::condition_executed) |
      (frame.input_domain_reset ? gpu_trace::input_domain_reset : 0u);
    set(gpu_trace::record_word_e::flags, flags);
    set(gpu_trace::record_word_e::host_subtitle_outcome,
        static_cast<std::uint32_t>(gpu_trace::host_subtitle_outcome_e::ordinary_record));
    set(gpu_trace::record_word_e::source_width, frame.depth_input_region.width());
    set(gpu_trace::record_word_e::source_height, frame.depth_input_region.height());
    set(gpu_trace::record_word_e::field_width,
        static_cast<std::uint32_t>(frame.field_width));
    set(gpu_trace::record_word_e::field_height,
        static_cast<std::uint32_t>(frame.field_height));
    set(gpu_trace::record_word_e::transaction_words,
        gpu_trace::transaction_word_count);
    std::memcpy(
      words.data() + base + gpu_trace::word_index(
        gpu_trace::record_word_e::transaction_begin
      ),
      &receipt,
      sizeof(receipt)
    );
    std::memcpy(
      words.data() + base + gpu_trace::word_index(
        gpu_trace::record_word_e::transaction_begin
      ) + sizeof(receipt) / sizeof(std::uint32_t),
      &request,
      sizeof(request)
    );
    const auto plane_state =
      base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_plane_begin);
    const auto target = std::bit_cast<std::uint32_t>(0.01f);
    const auto plane = current_subtitle_plane(
      frame, subtitle_current, subtitle_current, 0.01f);
    std::copy(plane.begin(), plane.end(), words.begin() + plane_state);
    const auto condition = base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_condition_begin);
    words[condition] = v2::subtitle_condition_param_schema;
    words[condition + 1u] = v2::subtitle_condition_param_tag;
    if (subtitle_current) {
      words[condition + 2u] = 1u;
      words[condition + 4u] = v2::subtitle_condition_param_fully_active_value;
      words[condition + 5u] = target;
    }
    set(gpu_trace::record_word_e::observation_timestamp_low, static_cast<std::uint32_t>(frame.matched_observation_timestamp_us));
    set(gpu_trace::record_word_e::observation_timestamp_high, static_cast<std::uint32_t>(frame.matched_observation_timestamp_us >> 32u));

    std::vector<std::uint8_t> bytes(words.size() * sizeof(std::uint32_t));
    std::memcpy(bytes.data(), words.data(), bytes.size());
    return bytes;
  }

  // The retired subtitle disposition of a reuse that held the earlier frame's text. It has no
  // enumerator any more: nothing writes it, and a reader rejects it.
  constexpr std::uint32_t retired_held_disposition = 5u;

  std::uint32_t trace_word(
    const std::vector<std::uint8_t> &bytes,
    const std::size_t index
  ) {
    std::uint32_t value = 0u;
    std::memcpy(&value, bytes.data() + index * sizeof(value), sizeof(value));
    return value;
  }

  void set_trace_word(
    std::vector<std::uint8_t> &bytes,
    const std::size_t index,
    const std::uint32_t value
  ) {
    std::memcpy(bytes.data() + index * sizeof(value), &value, sizeof(value));
  }

  // A usable observation with `covered` protected source pixels held at the plane.
  models::host_sbs_subtitle_plane::words_t protected_subtitle_plane(
    const platf::sbs_debug::frame &frame, const std::uint32_t covered = 4000u
  ) {
    auto words = current_subtitle_plane(frame, true);
    words[v2::subtitle_plane_adaptive_offset + 13u] = covered;
    return words;
  }

  // The six words the draw reads for a plane state that holds text at its plane.
  models::host_sbs_subtitle_plane::condition_words_t active_condition(
    const models::host_sbs_subtitle_plane::words_t &plane
  ) {
    models::host_sbs_subtitle_plane::condition_words_t words {};
    words[0u] = v2::subtitle_condition_param_schema;
    words[1u] = v2::subtitle_condition_param_tag;
    words[v2::subtitle_condition_param_current_count_word] = 1u;
    words[v2::subtitle_condition_param_active_word] = v2::subtitle_condition_param_fully_active_value;
    words[v2::subtitle_condition_param_target_word] = plane[v2::subtitle_plane_adaptive_offset + 3u];
    return words;
  }

  struct text_protection_fixture {
    platf::sbs_debug::frame completed;
    models::host_sbs_subtitle_plane::words_t plane {};
    std::array<std::uint32_t, v2::text_identity_word_count> identity {};
    std::vector<float> state;
  };

  // One completed observation whose mask is current and protects pixels: its plane state, the
  // identity that names it, and a scene state published for the same source time.
  text_protection_fixture current_text_protection_fixture() {
    text_protection_fixture fixture;
    auto &completed = fixture.completed;
    completed = subtitle_frame({24u, 0u, 746u, 434u}, 1280u, 720u);
    completed.matched_frame_id = 0x200000041ull;
    completed.matched_observation_timestamp_us = 0x300000001ull;
    completed.depth_input_region.analysis_generation = 0x400000011ull;
    fixture.plane = protected_subtitle_plane(completed);

    auto &identity = fixture.identity;
    identity[0u] = v2::text_identity_schema;
    identity[1u] = v2::text_identity_tag;
    identity[2u] = 1u;
    identity[3u] = 0u;
    identity[4u] = static_cast<std::uint32_t>(completed.matched_frame_id);
    identity[5u] = static_cast<std::uint32_t>(completed.matched_frame_id >> 32u);
    identity[6u] = static_cast<std::uint32_t>(completed.depth_input_region.analysis_generation);
    identity[7u] = static_cast<std::uint32_t>(completed.depth_input_region.analysis_generation >> 32u);
    identity[8u] = completed.depth_input_region.width();
    identity[9u] = completed.depth_input_region.height();
    identity[11u] = models::text_mask_source_crop_height(identity[8u], identity[9u]);
    identity[10u] = identity[9u] - identity[11u];
    identity[12u] = static_cast<std::uint32_t>(completed.field_width);
    identity[13u] = static_cast<std::uint32_t>(completed.field_height);
    // Words 14 and 15 are reserved and stay zero.
    identity[16u] = completed.field_content.left;
    identity[17u] = completed.field_content.top;
    identity[18u] = completed.field_content.right;
    identity[19u] = completed.field_content.bottom;
    identity[20u] = static_cast<std::uint32_t>(completed.matched_observation_timestamp_us);
    identity[21u] = static_cast<std::uint32_t>(completed.matched_observation_timestamp_us >> 32u);
    identity[22u] = v2::text_identity_recipe;
    identity[v2::text_identity_matte_valid_word] = 1u;

    // The scene-state tests validate its seal separately; these tests join the identity to
    // a full-sized completed state.
    fixture.state.resize(v2::state_float_count, 0.0f);
    fixture.state[v2::frame_valid] = 1.0f;
    fixture.state[v2::renderer_authorization_bits] = std::bit_cast<float>(v2::contract_tag);
    fixture.state[v2::joint_plane_mode_bits] = std::bit_cast<float>(v2::adaptive_policy_id);
    fixture.state[v2::gain_last_observation_low] = std::bit_cast<float>(identity[20u]);
    fixture.state[v2::gain_last_observation_high] = std::bit_cast<float>(identity[21u]);
    return fixture;
  }

  bool identity_matches(const text_protection_fixture &fixture) {
    return dump_detail::text_identity_matches_completion(
      word_bytes(fixture.identity), word_bytes(fixture.plane), fixture.state, fixture.completed);
  }

  class scoped_dump_trigger_environment {
  public:
    scoped_dump_trigger_environment():
        diagnostics_enabled_(config::sunshine.diagnostics_enabled) {
      if (const char *value = std::getenv("APOLLO_SBS_DUMP")) {
        previous_directory_ = value;
      }
      root_ = std::filesystem::temp_directory_path() /
              ("apollo_dump_trigger_" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()
              ));
      std::error_code error;
      ready_ = std::filesystem::create_directory(root_, error) && !error;
      if (ready_) {
        std::ofstream trigger(root_ / "dump.trigger", std::ios::binary);
        trigger << "dump\n";
        ready_ = trigger.good() && _putenv_s("APOLLO_SBS_DUMP", root_.string().c_str()) == 0;
      }
      config::sunshine.diagnostics_enabled = true;
    }

    ~scoped_dump_trigger_environment() {
      config::sunshine.diagnostics_enabled = diagnostics_enabled_;
      _putenv_s(
        "APOLLO_SBS_DUMP",
        previous_directory_ ? previous_directory_->c_str() : ""
      );
      std::error_code error;
      std::filesystem::remove_all(root_, error);
    }

    bool ready() const noexcept {
      return ready_;
    }

  private:
    bool diagnostics_enabled_ = false;
    std::optional<std::string> previous_directory_;
    std::filesystem::path root_;
    bool ready_ = false;
  };

  TEST(SbsDebugDumpGpuTraceTest, NativeValidatorAuthenticatesMatchedNormalPendingRoot) {
    const auto frame = gpu_trace_frame();
    const auto ring = canonical_gpu_trace_ring(frame);
    ASSERT_TRUE(dump_detail::gpu_trace_ring_is_canonical(ring, frame));
    const auto base = gpu_trace::record_base(0u);
    const auto flags = trace_word(
      ring, base + gpu_trace::word_index(gpu_trace::record_word_e::flags)
    );
    EXPECT_EQ(flags & gpu_trace::dump_forced, 0u)
      << "a dump may harvest a root that was already pending before the request";
  }

  TEST(SbsDebugDumpGpuTraceTest, MatchedPublicationClockMustEqualSourceTransaction) {
    auto frame = gpu_trace_frame();
    const auto ring = canonical_gpu_trace_ring(frame);
    frame.matched_observation_timestamp_us = 1'000'000u + frame.matched_frame_id;
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(ring, frame));
    ++frame.matched_observation_timestamp_us;
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(ring, frame));
  }

  TEST(SbsDebugDumpGpuTraceTest, SingleHighFieldExtentOwnsTheHighDomainIdentity) {
    auto frame = gpu_trace_frame();
    frame.model_width = 1540;
    frame.model_height = 868;
    frame.raw_width = 1540;
    frame.raw_height = 868;
    frame.field_width = 1540;
    frame.field_height = 868;
    frame.field_content = {0u, 0u, 1540u, 868u};
    frame.depth_input_region.tensor_content = frame.field_content;
    const auto ring = canonical_gpu_trace_ring(frame);
    ASSERT_TRUE(dump_detail::gpu_trace_ring_is_canonical(ring, frame));

    const auto base = gpu_trace::record_base(0u);
    EXPECT_EQ(
      trace_word(ring, base + gpu_trace::word_index(
        gpu_trace::record_word_e::field_width)),
      1540u
    );
    EXPECT_EQ(
      trace_word(ring, base + gpu_trace::word_index(
        gpu_trace::record_word_e::field_height)),
      868u
    );
    const auto high_domain = models::near_identical_input_domain_tag(
      frame.depth_input_region,
      frame.color_space,
      static_cast<std::uint32_t>(frame.model_width),
      static_cast<std::uint32_t>(frame.model_height)
    );
    EXPECT_EQ(
      gpu_trace::join_u64(
        trace_word(ring, base + gpu_trace::word_index(
          gpu_trace::record_word_e::domain_tag_low)),
        trace_word(ring, base + gpu_trace::word_index(
          gpu_trace::record_word_e::domain_tag_high))
      ),
      high_domain
    );

    auto wrong_field_claim = frame;
    --wrong_field_claim.field_width;
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(ring, wrong_field_claim));
  }

  TEST(SbsDebugDumpTensorGridTest, AuthenticatesSingleHighButRejectsCoarseAndSplitGrid) {
    auto coarse = gpu_trace_frame();
    EXPECT_FALSE(dump_detail::capture_tensor_grid_is_authenticated(coarse));

    auto single_high = coarse;
    single_high.model_width = 1540;
    single_high.model_height = 868;
    single_high.raw_width = 1540;
    single_high.raw_height = 868;
    single_high.field_width = 1540;
    single_high.field_height = 868;
    single_high.field_content = {0u, 0u, 1540u, 868u};
    single_high.depth_input_region.tensor_content = single_high.field_content;
    EXPECT_TRUE(dump_detail::capture_tensor_grid_is_authenticated(single_high));

    struct fused_shape_case_t {
      std::uint32_t source_width;
      std::uint32_t source_height;
      int coarse_width;
      int coarse_height;
    };
    constexpr std::array fused_shapes {
      fused_shape_case_t {1920u, 1080u, 770, 434},
      fused_shape_case_t {2560u, 1080u, 1022, 434},
      fused_shape_case_t {3440u, 1440u, 1036, 434},
      fused_shape_case_t {1080u, 1920u, 434, 770},
      fused_shape_case_t {1080u, 2560u, 434, 1022},
      fused_shape_case_t {1440u, 3440u, 434, 1036},
      fused_shape_case_t {1080u, 1080u, 434, 434},
    };
    for (const auto &test_case : fused_shapes) {
      auto supported = coarse;
      supported.model_width = 2 * test_case.coarse_width;
      supported.model_height = 2 * test_case.coarse_height;
      supported.raw_width = supported.model_width;
      supported.raw_height = supported.model_height;
      supported.field_width = supported.model_width;
      supported.field_height = supported.model_height;
      supported.field_content = {
        0u,
        0u,
        static_cast<std::uint32_t>(supported.model_width),
        static_cast<std::uint32_t>(supported.model_height),
      };
      supported.depth_input_region.source_width = test_case.source_width;
      supported.depth_input_region.source_height = test_case.source_height;
      supported.depth_input_region.right = test_case.source_width;
      supported.depth_input_region.bottom = test_case.source_height;
      supported.depth_input_region.tensor_content = supported.field_content;
      SCOPED_TRACE(
        std::to_string(test_case.source_width) + "x" +
        std::to_string(test_case.source_height)
      );
      EXPECT_TRUE(dump_detail::capture_tensor_grid_is_authenticated(supported));
    }

    auto stale_split_grid = single_high;
    stale_split_grid.model_width = 770;
    stale_split_grid.model_height = 434;
    stale_split_grid.raw_width = 770;
    stale_split_grid.raw_height = 434;
    EXPECT_FALSE(dump_detail::capture_tensor_grid_is_authenticated(stale_split_grid));

    auto unsupported_high_claim = single_high;
    --unsupported_high_claim.model_width;
    unsupported_high_claim.raw_width = unsupported_high_claim.model_width;
    unsupported_high_claim.field_width = unsupported_high_claim.model_width;
    unsupported_high_claim.field_content.right =
      static_cast<std::uint32_t>(unsupported_high_claim.model_width);
    unsupported_high_claim.depth_input_region.tensor_content =
      unsupported_high_claim.field_content;
    EXPECT_FALSE(dump_detail::capture_tensor_grid_is_authenticated(
      unsupported_high_claim
    ));
  }

  TEST(SbsDebugDumpTensorGridTest, SingleHighRequiresExactCompositeRuntimeProvenance) {
    auto high = gpu_trace_frame();
    const auto &calibration = v2::model_calibrations.front();
    high.raw_model_provenance = std::make_shared<models::raw_model_provenance_t>(
      models::raw_model_provenance_t {
        .depth_model = std::string {calibration.depth_model},
        .depth_model_url = std::string {calibration.depth_model_url},
        .onnx_sha256 = std::string {calibration.onnx_sha256},
        .preprocess_profile = std::string {calibration.preprocess.profile},
        .preprocess_source_closure_sha256 =
          std::string {calibration.preprocess.source_closure_sha256},
      }
    );
    EXPECT_FALSE(dump_detail::composite_runtime_provenance_is_authenticated(high));
    const std::string engine_artifact =
      std::string {models::prod_zipdepth_convex2x::logical_model} + "." +
      std::string {models::prod_zipdepth_convex2x::engine_recipe} +
      ".cache-" + std::string(64u, 'a') + ".engine";
    high.composite_depth_runtime_provenance =
      std::make_shared<models::composite_depth_runtime_provenance_t>(
        models::composite_depth_runtime_provenance_t {
          .model = std::string {models::prod_zipdepth_convex2x::logical_model},
          .onnx_sha256 =
            std::string {models::prod_zipdepth_convex2x::fused_onnx_sha256},
          .embedded_dav2_onnx_sha256 =
            std::string {models::prod_zipdepth_convex2x::dav2_onnx_sha256},
          .zipdepth_checkpoint_sha256 =
            std::string {models::prod_zipdepth_convex2x::zipdepth_checkpoint_sha256},
          .guidance_preprocess_source_closure_sha256 =
            std::string {calibration.preprocess.source_closure_sha256},
          .engine_recipe =
            std::string {models::prod_zipdepth_convex2x::engine_recipe},
          .engine_artifact = engine_artifact,
          .active_engine_manifest =
            std::string {models::prod_zipdepth_convex2x::logical_model} +
            ".active-engine.json",
        }
      );
    EXPECT_TRUE(dump_detail::composite_runtime_provenance_is_authenticated(high));

    auto stale = high;
    auto stale_runtime =
      std::make_shared<models::composite_depth_runtime_provenance_t>(
        *high.composite_depth_runtime_provenance
      );
    stale_runtime->engine_recipe = "stale";
    stale.composite_depth_runtime_provenance = std::move(stale_runtime);
    EXPECT_FALSE(dump_detail::composite_runtime_provenance_is_authenticated(stale));
  }

  TEST(SbsDebugDumpTensorGridTest, PortraitSingleHighPassesSubtitleCaptureGate) {
    int resource_sentinel = 0;
    auto *const resource =
      reinterpret_cast<ID3D11ShaderResourceView *>(&resource_sentinel);
    struct portrait_case_t {
      std::uint32_t source_width;
      std::uint32_t source_height;
      int field_width;
      int field_height;
    };
    constexpr std::array portrait_shapes {
      portrait_case_t {1080u, 1920u, 868, 1540},
      portrait_case_t {1080u, 2560u, 868, 2044},
      portrait_case_t {1440u, 3440u, 868, 2072},
    };
    for (const auto &test_case : portrait_shapes) {
      auto completed = gpu_trace_frame();
      completed.model_width = test_case.field_width;
      completed.model_height = test_case.field_height;
      completed.raw_width = test_case.field_width;
      completed.raw_height = test_case.field_height;
      completed.field_width = test_case.field_width;
      completed.field_height = test_case.field_height;
      completed.field_content = {
        0u,
        0u,
        static_cast<std::uint32_t>(test_case.field_width),
        static_cast<std::uint32_t>(test_case.field_height),
      };
      completed.depth_input_region.source_width = test_case.source_width;
      completed.depth_input_region.source_height = test_case.source_height;
      completed.depth_input_region.right = test_case.source_width;
      completed.depth_input_region.bottom = test_case.source_height;
      completed.depth_input_region.tensor_content = completed.field_content;
      completed.shadow_final_parallax = resource;
      completed.subtitle_plane_state = resource;
      completed.subtitle_condition_params = resource;
      completed.text_identity = resource;
      completed.text_band = resource;
      completed.text_mask_width = 544u;
      completed.text_mask_height = 960u;
      SCOPED_TRACE(
        std::to_string(test_case.field_width) + "x" +
        std::to_string(test_case.field_height)
      );
      ASSERT_TRUE(dump_detail::capture_tensor_grid_is_authenticated(completed));
      EXPECT_TRUE(dump_detail::subtitle_capture_resources_are_authenticated(completed));
      auto wrong_mask = completed;
      std::swap(wrong_mask.text_mask_width, wrong_mask.text_mask_height);
      EXPECT_FALSE(dump_detail::subtitle_capture_resources_are_authenticated(wrong_mask));
      for (auto member : {
             &platf::sbs_debug::frame::shadow_final_parallax,
             &platf::sbs_debug::frame::subtitle_condition_params,
             &platf::sbs_debug::frame::text_band,
           }) {
        auto partial = completed;
        partial.*member = nullptr;
        EXPECT_FALSE(dump_detail::subtitle_capture_resources_are_authenticated(partial));
      }
      auto uncalibrated = completed;
      --uncalibrated.model_width;
      EXPECT_FALSE(dump_detail::subtitle_capture_resources_are_authenticated(uncalibrated));
      completed.subtitle_work_suppressed = true;
      completed.text_band = nullptr;
      EXPECT_TRUE(dump_detail::subtitle_capture_resources_are_authenticated(completed))
        << "a completion that did no subtitle work has no subtitle evidence to complete";
    }

    auto none = gpu_trace_frame();
    EXPECT_TRUE(dump_detail::subtitle_capture_resources_are_authenticated(none));

    auto state_only = gpu_trace_frame();
    state_only.subtitle_plane_state = resource;
    EXPECT_TRUE(dump_detail::subtitle_capture_resources_are_authenticated(state_only))
      << "a plane state with no identity is a frame nothing was published for";

    auto identity_only = gpu_trace_frame();
    identity_only.text_identity = resource;
    EXPECT_FALSE(dump_detail::subtitle_capture_resources_are_authenticated(identity_only));

    auto missing_rest = gpu_trace_frame();
    missing_rest.subtitle_plane_state = resource;
    missing_rest.text_identity = resource;
    EXPECT_FALSE(dump_detail::subtitle_capture_resources_are_authenticated(missing_rest));
  }

  TEST(SbsDebugDumpTensorGridTest, MaskProfileFollowsTheAnalysisRectangleAndAllowsBoundaryHold) {
    int sentinel = 0;
    auto *const resource = reinterpret_cast<ID3D11ShaderResourceView *>(&sentinel);
    auto frame = gpu_trace_frame();
    frame.shadow_final_parallax = frame.subtitle_plane_state = frame.subtitle_condition_params = resource;
    frame.text_identity = frame.text_band = resource;
    const auto set_crop = [&](const UINT width, const UINT height) {
      const models::depth_source_rect_t rect {10u, 20u, 10u + width, 20u + height};
      const auto plan = models::plan_host_sbs_v2_adaptive_video_region(rect, 1920u, 1080u);
      ASSERT_TRUE(plan);
      frame.model_width = 2 * plan->tensor_shape.width;
      frame.model_height = 2 * plan->tensor_shape.height;
      frame.depth_input_region = {
        1920u, 1080u, rect.left, rect.top, rect.right, rect.bottom,
        *models::host_sbs_convex2x_content_rect(plan->tensor_content, plan->tensor_shape),
        1u, models::depth_analysis_authority_e::chromium_video
      };
    };
    const auto accepts = [&](const UINT width, const UINT height) {
      frame.text_mask_width = width;
      frame.text_mask_height = height;
      return dump_detail::subtitle_capture_resources_are_authenticated(frame);
    };
    ASSERT_NO_FATAL_FAILURE(set_crop(600u, 600u));
    EXPECT_TRUE(accepts(704u, 704u));
    EXPECT_FALSE(accepts(960u, 544u));
    EXPECT_FALSE(accepts(0u, 0u));
    ASSERT_NO_FATAL_FAILURE(set_crop(1550u, 1000u));
    EXPECT_TRUE(accepts(832u, 608u));
    EXPECT_TRUE(accepts(960u, 544u));
    ASSERT_NO_FATAL_FAILURE(set_crop(1500u, 1000u));
    EXPECT_TRUE(accepts(832u, 608u));
    EXPECT_FALSE(accepts(960u, 544u));
    frame.text_rows_given = 10u;
    EXPECT_TRUE(accepts(0u, 0u));
    EXPECT_FALSE(accepts(832u, 608u));
  }

  TEST(SbsDebugDumpTextProtectionTest, IdentityNamesTheObservationOfThePlaneState) {
    const auto fixture = current_text_protection_fixture();
    ASSERT_TRUE(plane_state_matches_frame(fixture.plane, fixture.completed));
    ASSERT_TRUE(identity_matches(fixture));
    for (std::size_t index = 0u; index < fixture.identity.size(); ++index) {
      auto forged = fixture;
      forged.identity[index] ^= 1u;
      EXPECT_FALSE(identity_matches(forged)) << "identity word " << index;
    }
    auto forged = fixture;
    forged.identity[2u] = forged.identity[v2::text_identity_matte_valid_word] = 2u;
    EXPECT_FALSE(identity_matches(forged));
    forged = fixture;
    forged.state[v2::control_reserved_0] = std::bit_cast<float>(1u);
    EXPECT_FALSE(identity_matches(forged));
    forged = fixture;
    forged.identity.back() = 1u;
    EXPECT_FALSE(identity_matches(forged));
    EXPECT_FALSE(dump_detail::text_identity_matches_completion(
      std::vector<std::uint8_t>(word_bytes(fixture.identity).size() - 4u),
      word_bytes(fixture.plane), fixture.state, fixture.completed));
  }

  TEST(SbsDebugDumpTextProtectionTest, MaskWordAgreesWithThePlaneStateAndTheScene) {
    const auto fixture = current_text_protection_fixture();
    constexpr auto mask_current = 2u;
    constexpr auto mask_current_copy = v2::text_identity_matte_valid_word;

    // The mask is current and the scene is usable, so the plane state must say both are.
    auto unusable = fixture;
    unusable.plane[v2::subtitle_plane_flags_word] = 0u;
    unusable.plane[v2::subtitle_plane_current_slot_mask_word] = 0u;
    EXPECT_FALSE(identity_matches(unusable));

    // A current mask can protect nothing.
    auto nothing_protected = fixture;
    nothing_protected.plane = current_subtitle_plane(fixture.completed, false);
    EXPECT_TRUE(identity_matches(nothing_protected));

    // The mask network did not run for the observation: the plane state cannot be usable.
    auto no_mask = fixture;
    no_mask.identity[mask_current] = no_mask.identity[mask_current_copy] = 0u;
    EXPECT_FALSE(identity_matches(no_mask));
    no_mask.plane = current_subtitle_plane(fixture.completed, false, false);
    EXPECT_TRUE(identity_matches(no_mask));

    // The scene's state is not published for this source time: nothing is usable either.
    auto stale_scene = fixture;
    stale_scene.state[v2::gain_last_observation_low] = std::bit_cast<float>(fixture.identity[20u] + 1u);
    EXPECT_FALSE(identity_matches(stale_scene));
    stale_scene.plane = current_subtitle_plane(fixture.completed, false, false);
    EXPECT_TRUE(identity_matches(stale_scene)) << "the mask stays current while the depth is not usable";

    auto invalid_scene = fixture;
    invalid_scene.state[v2::frame_valid] = 0.0f;
    EXPECT_FALSE(identity_matches(invalid_scene));
    invalid_scene.state[v2::renderer_authorization_bits] = 0.0f;
    invalid_scene.plane = current_subtitle_plane(fixture.completed, false, false);
    EXPECT_TRUE(identity_matches(invalid_scene));

    // A picture too large for the mask cannot have a current one.
    auto too_large = fixture;
    too_large.completed.depth_input_region.source_width =
      too_large.completed.depth_input_region.right = v2::text_band_max_extent + 1u;
    EXPECT_FALSE(identity_matches(too_large));
  }

  // The clock in identity words 20/21, and the scene state's clock it is compared with.
  void set_identity_clock(text_protection_fixture &fixture, const std::uint64_t clock) {
    fixture.identity[20u] = static_cast<std::uint32_t>(clock);
    fixture.identity[21u] = static_cast<std::uint32_t>(clock >> 32u);
  }

  void set_scene_clock(text_protection_fixture &fixture, const std::uint64_t clock) {
    fixture.state[v2::gain_last_observation_low] = std::bit_cast<float>(static_cast<std::uint32_t>(clock));
    fixture.state[v2::gain_last_observation_high] = std::bit_cast<float>(static_cast<std::uint32_t>(clock >> 32u));
  }

  TEST(SbsDebugDumpTextProtectionTest, KeptDepthIdentityCarriesTheScenesOlderClockUnderTheFramesOwnPlane) {
    // The completed frame's text was observed against a kept depth: the plane state is the
    // completed frame's, while the identity and the scene's state carry the earlier clock of
    // the frame the depth was inferred for.
    auto kept = current_text_protection_fixture();
    const auto frame_clock = kept.completed.matched_observation_timestamp_us;
    const auto scene_clock = frame_clock - 33333u;
    set_identity_clock(kept, scene_clock);
    set_scene_clock(kept, scene_clock);
    kept.completed.gpu_undecided_completion = true;
    ASSERT_TRUE(plane_state_matches_frame(kept.plane, kept.completed));
    ASSERT_TRUE(identity_matches(kept));

    // Only a root the GPU decided can keep a depth.
    auto forced = kept;
    forced.completed.gpu_undecided_completion = false;
    EXPECT_FALSE(identity_matches(forced));

    // The kept depth is never newer than the frame observed against it.
    auto newer = kept;
    set_identity_clock(newer, frame_clock + 1u);
    set_scene_clock(newer, frame_clock + 1u);
    EXPECT_FALSE(identity_matches(newer));

    // The clock is the one the scene's state carries, not any earlier one.
    auto other_clock = kept;
    set_identity_clock(other_clock, scene_clock - 1u);
    EXPECT_FALSE(identity_matches(other_clock));
    auto other_scene = kept;
    set_scene_clock(other_scene, scene_clock + 1u);
    EXPECT_FALSE(identity_matches(other_scene));

    // An equal clock is the frame's own and needs no kept depth.
    auto own = kept;
    set_identity_clock(own, frame_clock);
    set_scene_clock(own, frame_clock);
    own.completed.gpu_undecided_completion = false;
    EXPECT_TRUE(identity_matches(own));
  }

  TEST(SbsDebugDumpTextProtectionTest, RetiredHeldShapeNamingAnOlderFrameIsRejected) {
    // The retired shape of a reuse: the plane state and the identity of an earlier frame, held
    // under a later completion. The text is now always the completed frame's own observation.
    auto held = current_text_protection_fixture();
    ++held.completed.matched_frame_id;
    held.completed.matched_observation_timestamp_us += 33333u;
    held.completed.gpu_undecided_completion = true;
    EXPECT_FALSE(plane_state_matches_frame(held.plane, held.completed));
    EXPECT_FALSE(identity_matches(held));

    // The same at an unchanged source time: the older frame is still not the completed one.
    auto same_time = current_text_protection_fixture();
    ++same_time.completed.matched_frame_id;
    same_time.completed.gpu_undecided_completion = true;
    EXPECT_FALSE(identity_matches(same_time));

    // An identity renamed to the completed frame does not make the older plane state current.
    auto renamed = held;
    renamed.identity[4u] = static_cast<std::uint32_t>(held.completed.matched_frame_id);
    renamed.identity[5u] = static_cast<std::uint32_t>(held.completed.matched_frame_id >> 32u);
    EXPECT_FALSE(identity_matches(renamed));
  }

  TEST(SbsDebugDumpTextProtectionTest, GivenMaskRowsAreTheIdentitysAndTheBands) {
    // A mask the host was given covers the text's own rows, not the whole picture.
    auto given = current_text_protection_fixture();
    const auto network_band = dump_detail::text_mask_rows(given.completed);
    ASSERT_TRUE(network_band);
    EXPECT_FALSE(network_band->given);
    EXPECT_EQ(network_band->count, models::text_mask_source_crop_height(1280u, 720u));
    EXPECT_EQ(network_band->count, 720u);
    EXPECT_EQ(network_band->top, 0u);

    constexpr std::uint32_t rows_top = 416u, rows = 96u;
    given.completed.text_rows_top = rows_top;
    given.completed.text_rows_given = rows;
    const auto given_rows = dump_detail::text_mask_rows(given.completed);
    ASSERT_TRUE(given_rows);
    EXPECT_TRUE(given_rows->given);
    EXPECT_EQ(given_rows->top, rows_top);
    EXPECT_EQ(given_rows->count, rows);
    EXPECT_FALSE(identity_matches(given)) << "the identity still names the whole picture";
    given.identity[10u] = rows_top;
    given.identity[11u] = rows;
    EXPECT_TRUE(identity_matches(given));
    auto wrong_top = given;
    ++wrong_top.identity[10u];
    EXPECT_FALSE(identity_matches(wrong_top));

    const auto band_accepts = [&](const platf::sbs_debug::frame &completed, const std::uint32_t height) {
      constexpr std::size_t row_bytes = 1280u * 8u;
      return dump_detail::subtitle_band_layout_is_authenticated(
        DXGI_FORMAT_R16G16B16A16_FLOAT, 1280u, height, row_bytes, row_bytes * height, completed);
    };
    ASSERT_NE(network_band->count, rows);
    EXPECT_TRUE(band_accepts(given.completed, rows));
    EXPECT_FALSE(band_accepts(given.completed, network_band->count))
      << "a given mask's band has its own rows, not the whole picture's";
    EXPECT_FALSE(band_accepts(current_text_protection_fixture().completed, rows));

    // Given rows lie inside the analysed picture.
    auto outside = given;
    outside.completed.text_rows_top = 720u - rows + 1u;
    outside.identity[10u] = outside.completed.text_rows_top;
    EXPECT_FALSE(dump_detail::text_mask_rows(outside.completed));
    EXPECT_FALSE(identity_matches(outside));
    EXPECT_FALSE(band_accepts(outside.completed, rows));
  }

  TEST(SbsDebugDumpTextProtectionTest, BandLayoutIsNativeDisplayColourOrOnePixel) {
    auto completed = current_text_protection_fixture().completed;
    const auto accepts = [&](const DXGI_FORMAT format, const std::uint32_t width, const std::uint32_t height,
                             const std::size_t row_bytes, const std::size_t byte_count) {
      return dump_detail::subtitle_band_layout_is_authenticated(
        format, width, height, row_bytes, byte_count, completed);
    };
    const auto band_height = models::text_mask_source_crop_height(1280u, 720u);
    constexpr std::size_t row_bytes = 1280u * 8u;
    const auto byte_count = row_bytes * band_height;
    EXPECT_TRUE(accepts(DXGI_FORMAT_R16G16B16A16_FLOAT, 1280u, band_height, row_bytes, byte_count));
    EXPECT_FALSE(accepts(DXGI_FORMAT_R32G32B32A32_FLOAT, 1280u, band_height, row_bytes * 2u, byte_count * 2u));
    EXPECT_FALSE(accepts(DXGI_FORMAT_R32_UINT, 1280u, band_height, row_bytes / 2u, byte_count / 2u));
    EXPECT_FALSE(accepts(DXGI_FORMAT_R16G16B16A16_FLOAT, 1280u, band_height, row_bytes + 8u, byte_count));
    EXPECT_FALSE(accepts(DXGI_FORMAT_R16G16B16A16_FLOAT, 1280u, band_height, row_bytes, byte_count - 1u));
    EXPECT_FALSE(accepts(DXGI_FORMAT_R16G16B16A16_FLOAT, 1281u, band_height, row_bytes, byte_count));
    EXPECT_FALSE(accepts(DXGI_FORMAT_R16G16B16A16_FLOAT, 1280u, band_height + 1u, row_bytes, byte_count));
    EXPECT_FALSE(accepts(DXGI_FORMAT_R16G16B16A16_FLOAT, 1u, 1u, 8u, 8u));

    completed.depth_input_region.source_width = completed.depth_input_region.right =
      v2::text_band_max_extent + 1u;
    EXPECT_TRUE(accepts(DXGI_FORMAT_R16G16B16A16_FLOAT, 1u, 1u, 8u, 8u));
    EXPECT_FALSE(accepts(DXGI_FORMAT_R16G16B16A16_FLOAT, 1u, 2u, 8u, 16u));
    EXPECT_FALSE(accepts(DXGI_FORMAT_R16G16B16A16_FLOAT, 1280u, band_height, row_bytes, byte_count));
  }

  TEST(SbsDebugDumpTextProtectionTest, ConditionWordsAgreeWithThePlaneState) {
    const auto frame = subtitle_frame({0u, 0u, 770u, 434u}, 1920u, 1080u);
    const auto matches = [](const models::host_sbs_subtitle_plane::condition_words_t &condition,
                            const models::host_sbs_subtitle_plane::words_t &plane) {
      return dump_detail::subtitle_condition_matches_plane_state(word_bytes(condition), word_bytes(plane));
    };
    const auto held = protected_subtitle_plane(frame);
    const auto active = active_condition(held);
    ASSERT_TRUE(matches(active, held));
    for (const auto &[word, value] : std::array<std::pair<std::size_t, std::uint32_t>, 6u> {{
           {0u, v2::subtitle_condition_param_schema + 1u},
           {1u, 0u},
           {v2::subtitle_condition_param_current_count_word, 2u},
           {v2::subtitle_condition_param_current_kind_mask_word, 1u},
           {v2::subtitle_condition_param_active_word, 1u},
           {v2::subtitle_condition_param_target_word, active[v2::subtitle_condition_param_target_word] ^ 1u},
         }}) {
      auto changed = active;
      changed[word] = value;
      EXPECT_FALSE(matches(changed, held)) << "condition word " << word;
    }

    // With nothing held at a plane the payload is zero under a fresh schema and tag.
    models::host_sbs_subtitle_plane::condition_words_t inactive {};
    inactive[0u] = v2::subtitle_condition_param_schema;
    inactive[1u] = v2::subtitle_condition_param_tag;
    EXPECT_FALSE(matches(inactive, held));
    const auto nothing_protected = current_subtitle_plane(frame, false);
    EXPECT_TRUE(matches(inactive, nothing_protected));
    EXPECT_FALSE(matches(active, nothing_protected));
    const auto unusable = current_subtitle_plane(frame, false, false);
    EXPECT_TRUE(matches(inactive, unusable));
    EXPECT_FALSE(matches({}, unusable)) << "a dumped condition always has its schema and tag";

    // Protected pixels over a scene sample that is not a number hold nothing at a plane.
    auto invalid_sample = held;
    invalid_sample[v2::subtitle_plane_adaptive_offset + 15u] = 1u;
    EXPECT_FALSE(matches(active, invalid_sample));
    EXPECT_TRUE(matches(inactive, invalid_sample));

    auto short_condition = word_bytes(active);
    short_condition.pop_back();
    EXPECT_FALSE(dump_detail::subtitle_condition_matches_plane_state(short_condition, word_bytes(held)));
    auto corrupt_plane = held;
    corrupt_plane[v2::subtitle_plane_current_slot_mask_word] = 3u;
    EXPECT_FALSE(matches(active, corrupt_plane));
  }

  TEST(SbsDebugDumpTensorGridTest, SingleHighRoiRetainsCoarsePlannerAndDoublesContent) {
    constexpr models::depth_source_rect_t semantic_rect {100u, 80u, 1700u, 980u};
    const auto coarse_plan = models::plan_host_sbs_v2_video_region(
      semantic_rect,
      1920u,
      1080u,
      {770, 434}
    );
    ASSERT_TRUE(coarse_plan);
    const auto high_content = models::host_sbs_convex2x_content_rect(
      coarse_plan->tensor_content,
      {770, 434}
    );
    ASSERT_TRUE(high_content);

    auto frame = gpu_trace_frame();
    frame.model_width = 1540;
    frame.model_height = 868;
    frame.raw_width = 1540;
    frame.raw_height = 868;
    frame.field_width = 1540;
    frame.field_height = 868;
    frame.field_content = *high_content;
    frame.depth_input_region.left = coarse_plan->source_rect.left;
    frame.depth_input_region.top = coarse_plan->source_rect.top;
    frame.depth_input_region.right = coarse_plan->source_rect.right;
    frame.depth_input_region.bottom = coarse_plan->source_rect.bottom;
    frame.depth_input_region.tensor_content = *high_content;
    frame.depth_input_region.analysis_generation = 7u;
    frame.depth_input_region.authority =
      models::depth_analysis_authority_e::foreground_client;
    frame.depth_video_plan = *coarse_plan;
    frame.window_region = platf::sbs_debug::window_region_snapshot {
      .authority_kind =
        platf::sbs_debug::window_region_authority_kind_e::foreground_client,
      .matched_frame_id = frame.matched_frame_id,
      .source_width = 1920u,
      .source_height = 1080u,
      .left = static_cast<std::int32_t>(semantic_rect.left),
      .top = static_cast<std::int32_t>(semantic_rect.top),
      .right = static_cast<std::int32_t>(semantic_rect.right),
      .bottom = static_cast<std::int32_t>(semantic_rect.bottom),
      .hwnd = 1u,
      .process_id = 2u,
      .generation = 3u,
      .latest_observation_age_ms_at_capture = 4u,
      .maximum_observation_age_ms = 100u,
      .geometry_continuity_ms_at_capture = 10u,
      .source_content_age_ms_at_capture = 5u,
    };
    frame.window_region_observer_status = "ok";
    frame.window_region_mapping_status = "ok";
    EXPECT_TRUE(dump_detail::capture_tensor_grid_is_authenticated(frame));

    auto stale_coarse_content = frame;
    stale_coarse_content.depth_input_region.tensor_content =
      coarse_plan->tensor_content;
    stale_coarse_content.field_content = coarse_plan->tensor_content;
    EXPECT_FALSE(dump_detail::capture_tensor_grid_is_authenticated(
      stale_coarse_content
    ));

    auto high_grid_planner = frame;
    high_grid_planner.depth_video_plan = models::plan_host_sbs_v2_video_region(
      semantic_rect,
      1920u,
      1080u,
      {1540, 868}
    );
    EXPECT_FALSE(dump_detail::capture_tensor_grid_is_authenticated(high_grid_planner));
  }

  TEST(SbsDebugDumpTensorGridTest, PortraitWindowOnLandscapeRequiresItsOwnExactProfile) {
    constexpr models::depth_source_rect_t crop {200u, 100u, 650u, 900u};
    const auto plan = models::plan_host_sbs_v2_adaptive_video_region(crop, 1920u, 1080u);
    ASSERT_TRUE(plan);
    EXPECT_EQ(plan->tensor_shape, (models::depth_tensor_shape_t {434, 770}));
    // The odd spare coarse column is on the right. A high-grid refit can move the phase.
    EXPECT_EQ(plan->tensor_content, (models::depth_tensor_content_rect_t {0u, 0u, 433u, 770u}));
    auto frame = gpu_trace_frame();
    frame.model_width = frame.raw_width = frame.field_width = 868;
    frame.model_height = frame.raw_height = frame.field_height = 1540;
    frame.field_content = {0u, 0u, 866u, 1540u};
    frame.depth_input_region = {
      .source_width = 1920u,
      .source_height = 1080u,
      .left = crop.left,
      .top = crop.top,
      .right = crop.right,
      .bottom = crop.bottom,
      .tensor_content = frame.field_content,
      .analysis_generation = 7u,
      .authority = models::depth_analysis_authority_e::chromium_video,
    };
    frame.depth_video_plan = plan;
    frame.window_region = platf::sbs_debug::window_region_snapshot {
      .authority_kind = platf::sbs_debug::window_region_authority_kind_e::chromium_video,
      .matched_frame_id = frame.matched_frame_id,
      .source_width = 1920u,
      .source_height = 1080u,
      .left = static_cast<std::int32_t>(crop.left),
      .top = static_cast<std::int32_t>(crop.top),
      .right = static_cast<std::int32_t>(crop.right),
      .bottom = static_cast<std::int32_t>(crop.bottom),
      .hwnd = 1u,
      .process_id = 2u,
      .document_id = 3,
      .video_id = 4,
      .generation = 5u,
      .maximum_observation_age_ms = 100u,
    };
    frame.window_region_observer_status = "ok";
    frame.window_region_mapping_status = "ok";
    EXPECT_TRUE(dump_detail::capture_tensor_grid_is_authenticated(frame));

    auto player = frame;
    player.depth_input_region.authority = models::depth_analysis_authority_e::foreground_client;
    player.window_region->authority_kind = platf::sbs_debug::window_region_authority_kind_e::foreground_client;
    player.window_region->document_id = player.window_region->video_id = 0;
    EXPECT_TRUE(dump_detail::capture_tensor_grid_is_authenticated(player));

    auto square = player;
    square.window_region->bottom = 550;
    square.depth_input_region.bottom = 550u;
    square.depth_video_plan = models::plan_host_sbs_v2_adaptive_video_region(
      {200u, 100u, 650u, 550u}, 1920u, 1080u
    );
    ASSERT_TRUE(square.depth_video_plan);
    EXPECT_FALSE(dump_detail::capture_tensor_grid_is_authenticated(square));
    square.model_height = square.raw_height = square.field_height = 868;
    square.field_content = square.depth_input_region.tensor_content = {0u, 0u, 868u, 868u};
    EXPECT_TRUE(dump_detail::capture_tensor_grid_is_authenticated(square));

    auto translated = frame;
    ++translated.window_region->left;
    ++translated.window_region->right;
    EXPECT_FALSE(dump_detail::capture_tensor_grid_is_authenticated(translated));
    auto wrong_padding = frame;
    wrong_padding.depth_video_plan->padded_area_fraction = 0.0f;
    EXPECT_FALSE(dump_detail::capture_tensor_grid_is_authenticated(wrong_padding));
    auto shifted = frame;
    shifted.field_content = shifted.depth_input_region.tensor_content = {1u, 0u, 867u, 1540u};
    EXPECT_FALSE(dump_detail::capture_tensor_grid_is_authenticated(shifted));

    // A coherent fixed-profile package is still stale when the crop selects a better profile.
    auto desktop = frame;
    desktop.depth_video_plan = models::plan_host_sbs_v2_video_region(crop, 1920u, 1080u, {770, 434});
    ASSERT_TRUE(desktop.depth_video_plan);
    desktop.model_width = desktop.raw_width = desktop.field_width = 1540;
    desktop.model_height = desktop.raw_height = desktop.field_height = 868;
    desktop.field_content = desktop.depth_input_region.tensor_content = {526u, 0u, 1014u, 868u};
    EXPECT_FALSE(dump_detail::capture_tensor_grid_is_authenticated(desktop));
  }

  TEST(SbsDebugDumpGpuTraceTest, OrdinaryReuseAuthenticatesItsOwnCurrentPlaneState) {
    auto completed = gpu_trace_frame();
    completed.gpu_undecided_completion = true;
    // The text of a reused frame is its own observation: its plane state names that frame.
    const auto plane = protected_subtitle_plane(completed);
    auto evidence = completed;
    --evidence.matched_frame_id;
    --evidence.matched_observation_timestamp_us;
    const auto older_plane = protected_subtitle_plane(evidence);

    auto ring = canonical_gpu_trace_ring(
      completed,
      gpu_trace::submission_class_e::gpu_undecided,
      cuda_conditional_graph::branch_e::reuse
    );
    const auto base = gpu_trace::record_base(0u);
    const auto plane_state_base = base + gpu_trace::word_index(
      gpu_trace::record_word_e::subtitle_plane_begin
    );
    const auto condition_base = base + gpu_trace::word_index(
      gpu_trace::record_word_e::subtitle_condition_begin
    );
    const auto publish = [&](std::vector<std::uint8_t> &target, const models::host_sbs_subtitle_plane::words_t &state) {
      for (std::size_t index = 0u; index < state.size(); ++index) {
        set_trace_word(target, plane_state_base + index, state[index]);
      }
      const auto condition = active_condition(state);
      for (std::size_t index = 0u; index < condition.size(); ++index) {
        set_trace_word(target, condition_base + index, condition[index]);
      }
    };
    publish(ring, plane);
    ASSERT_TRUE(dump_detail::gpu_trace_ring_is_canonical(ring, completed));
    EXPECT_TRUE(plane_state_matches_frame(plane, completed));

    EXPECT_FALSE(plane_state_matches_frame(older_plane, completed))
      << "an authenticated ordinary reuse does not hold the plane state of an earlier frame";
    auto older_ring = ring;
    publish(older_ring, older_plane);
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(older_ring, completed))
      << "a reuse's trace row names its own frame and source time";
  }

  TEST(SbsDebugDumpGpuTraceTest, NativeValidatorRejectsTornAuthDerivedAndDomainDrift) {
    const auto frame = gpu_trace_frame();
    const auto canonical = canonical_gpu_trace_ring(frame);
    const auto base = gpu_trace::record_base(0u);
    const auto transaction = base + gpu_trace::word_index(
      gpu_trace::record_word_e::transaction_begin
    );
    const auto plane_state = base + gpu_trace::word_index(
      gpu_trace::record_word_e::subtitle_plane_begin
    );
    const auto condition = base + gpu_trace::word_index(
      gpu_trace::record_word_e::subtitle_condition_begin
    );
    const auto reject = [&](const std::size_t index, const std::uint32_t value) {
      auto changed = canonical;
      set_trace_word(changed, index, value);
      EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(changed, frame));
    };
    reject(gpu_trace::word_index(gpu_trace::header_word_e::tag), 0u);
    reject(base + gpu_trace::word_index(gpu_trace::record_word_e::commit_tag), 0u);
    reject(base + gpu_trace::word_index(gpu_trace::record_word_e::sequence_low), 9u);
    reject(transaction + 1u, trace_word(canonical, transaction + 1u) ^ 1u);
    reject(
      base + gpu_trace::word_index(gpu_trace::record_word_e::depth_disposition),
      static_cast<std::uint32_t>(gpu_trace::depth_disposition_e::reuse)
    );
    reject(
      base + gpu_trace::word_index(gpu_trace::record_word_e::domain_tag_low),
      trace_word(
        canonical,
        base + gpu_trace::word_index(gpu_trace::record_word_e::domain_tag_low)
      ) ^ 1u
    );
    reject(condition + 5u, trace_word(canonical, condition + 5u) ^ 1u);
    reject(plane_state + 2u, trace_word(canonical, plane_state + 2u) | 0x10u);
    reject(plane_state + v2::subtitle_plane_current_slot_mask_word, 3u);
    reject(plane_state + v2::subtitle_plane_history_reset_mask_word, 1u);
  }

  TEST(SbsDebugDumpGpuTraceTest, AbstentionCannotClaimAUsableObservationWithNothingProtected) {
    const auto frame = gpu_trace_frame();
    const auto abstention = canonical_gpu_trace_ring(
      frame, gpu_trace::submission_class_e::force_infer,
      cuda_conditional_graph::branch_e::infer, true, false);
    const auto base = gpu_trace::record_base(0u);
    const auto plane = base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_plane_begin);
    const auto condition = base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_condition_begin);
    ASSERT_TRUE(dump_detail::gpu_trace_ring_is_canonical(abstention, frame));
    EXPECT_EQ(trace_word(abstention, plane + v2::subtitle_plane_flags_word), 0u);
    EXPECT_EQ(trace_word(abstention, plane + v2::subtitle_plane_current_slot_mask_word), 0u);

    auto forged_empty_authority = abstention;
    set_trace_word(forged_empty_authority, plane + v2::subtitle_plane_flags_word, v2::subtitle_plane_current_valid_flag);
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(forged_empty_authority, frame))
      << "a root without the mask network's child cannot claim a usable observation, even an empty one";
    auto forged_active = canonical_gpu_trace_ring(frame);
    std::memcpy(forged_active.data() + base * sizeof(std::uint32_t),
                abstention.data() + base * sizeof(std::uint32_t),
                gpu_trace::word_index(gpu_trace::record_word_e::subtitle_plane_begin) * sizeof(std::uint32_t));
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(forged_active, frame));

    auto valid_empty = canonical_gpu_trace_ring(frame);
    set_trace_word(valid_empty, plane + v2::subtitle_plane_current_slot_mask_word, 0u);
    for (std::size_t index = 2u; index < v2::subtitle_condition_param_word_count; ++index)
      set_trace_word(valid_empty, condition + index, 0u);
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(valid_empty, frame))
      << "a root whose mask network ran may publish a usable observation that protects nothing";
  }

  // The record of a root whose mask the host was given: it asks for an observation without the
  // mask network (work 2, so an abstention), and its plane holds the given text.
  std::vector<std::uint8_t> given_text_gpu_trace_ring(const platf::sbs_debug::frame &frame) {
    auto ring = canonical_gpu_trace_ring(frame, gpu_trace::submission_class_e::gpu_undecided);
    const auto base = gpu_trace::record_base(0u);
    constexpr std::uint64_t token = 0x1020304050607080ull;
    const auto request = cuda_conditional_graph::make_request(
      token, cuda_conditional_graph::work_flag_e::subtitle_observation
    );
    const auto receipt = cuda_conditional_graph::resolve_proposal(
      cuda_conditional_graph::make_proposal(cuda_conditional_graph::branch_e::infer, token), request, false
    );
    const auto transaction = base + gpu_trace::word_index(gpu_trace::record_word_e::transaction_begin);
    std::memcpy(ring.data() + transaction * sizeof(std::uint32_t), &receipt, sizeof(receipt));
    std::memcpy(ring.data() + (transaction + 8u) * sizeof(std::uint32_t), &request, sizeof(request));
    set_trace_word(
      ring, base + gpu_trace::word_index(gpu_trace::record_word_e::expected_work),
      cuda_conditional_graph::work_flags_value(cuda_conditional_graph::work_flag_e::subtitle_observation)
    );
    set_trace_word(
      ring, base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_disposition),
      static_cast<std::uint32_t>(gpu_trace::subtitle_disposition_e::abstention)
    );
    return ring;
  }

  TEST(SbsDebugDumpGpuTraceTest, AbstentionHoldsTextOnlyWhenTheMaskWasGiven) {
    auto frame = gpu_trace_frame();
    const auto ring = given_text_gpu_trace_ring(frame);
    const auto base = gpu_trace::record_base(0u);
    const auto plane = base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_plane_begin);
    ASSERT_EQ(trace_word(ring, plane + v2::subtitle_plane_current_slot_mask_word), 1u);
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(ring, frame))
      << "without given rows the dump's own abstention holds no text";

    auto given = frame;
    given.text_rows_top = 800u;
    given.text_rows_given = 160u;
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(ring, given))
      << "a given mask is observed without the mask network and can hold text";

    // A given mask takes the mask network's place: its root never asks for the network.
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(canonical_gpu_trace_ring(frame), frame));
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(canonical_gpu_trace_ring(given), given));

    // The mask network's own abstention holds no text, whatever the package says of its rows.
    auto network_abstention = canonical_gpu_trace_ring(
      given, gpu_trace::submission_class_e::gpu_undecided,
      cuda_conditional_graph::branch_e::infer, true, false);
    ASSERT_TRUE(dump_detail::gpu_trace_ring_is_canonical(network_abstention, frame));
    for (std::size_t index = 0u; index < gpu_trace::subtitle_plane_word_count + gpu_trace::subtitle_condition_word_count; ++index) {
      set_trace_word(network_abstention, plane + index, trace_word(ring, plane + index));
    }
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(network_abstention, frame));

    // An earlier root is held only to the work it asked for: the ring does not record whether
    // its mask was given, and a text game's later frame may have no text of its own.
    auto later = frame;
    ++later.matched_frame_id;
    later.matched_observation_timestamp_us += 33333u;
    auto two = canonical_gpu_trace_ring(later);
    const auto second = gpu_trace::record_base(1u);
    std::memcpy(
      two.data() + second * sizeof(std::uint32_t), two.data() + base * sizeof(std::uint32_t),
      gpu_trace::record_word_count * sizeof(std::uint32_t)
    );
    std::memcpy(
      two.data() + base * sizeof(std::uint32_t), ring.data() + base * sizeof(std::uint32_t),
      gpu_trace::record_word_count * sizeof(std::uint32_t)
    );
    set_trace_word(two, second + gpu_trace::word_index(gpu_trace::record_word_e::sequence_low), 2u);
    set_trace_word(two, gpu_trace::word_index(gpu_trace::header_word_e::next_sequence_low), 3u);
    set_trace_word(two, gpu_trace::word_index(gpu_trace::header_word_e::next_slot), 2u);
    set_trace_word(two, gpu_trace::word_index(gpu_trace::header_word_e::committed_count), 2u);
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(two, later));
  }

  TEST(SbsDebugDumpGpuTraceTest, ReuseRowRejectsAnOlderStateEvenAtTheCurrentTimestamp) {
    auto completed = gpu_trace_frame();
    completed.gpu_undecided_completion = true;
    auto evidence = completed;
    --evidence.matched_frame_id;
    // An earlier frame's state at the same source time is still not this frame's observation.
    const auto plane = current_subtitle_plane(evidence, true, true, 0.01f);
    const auto ring = canonical_gpu_trace_ring(
      completed, gpu_trace::submission_class_e::gpu_undecided,
      cuda_conditional_graph::branch_e::reuse);
    const auto base = gpu_trace::record_base(0u);
    const auto plane_base = base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_plane_begin);
    ASSERT_TRUE(dump_detail::gpu_trace_ring_is_canonical(ring, completed));
    EXPECT_FALSE(plane_state_matches_frame(plane, completed));
    auto older = ring;
    for (std::size_t index = 0u; index < plane.size(); ++index)
      set_trace_word(older, plane_base + index, plane[index]);
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(older, completed));
    auto future = ring;
    set_trace_word(future, plane_base + v2::subtitle_plane_observation_timestamp_offset,
                   static_cast<std::uint32_t>(completed.matched_observation_timestamp_us + 1u));
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(future, completed));
  }

  TEST(SbsDebugDumpGpuTraceTest, ForceReuseIsInvalidButSubtitleFallbackRemainsExact) {
    const auto frame = gpu_trace_frame();
    const auto invalid = canonical_gpu_trace_ring(
      frame,
      gpu_trace::submission_class_e::force_infer,
      cuda_conditional_graph::branch_e::reuse,
      true
    );
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(invalid, frame));
    const auto base = gpu_trace::record_base(0u);
    EXPECT_EQ(
      trace_word(invalid, base + gpu_trace::word_index(
        gpu_trace::record_word_e::depth_disposition)),
      static_cast<std::uint32_t>(gpu_trace::depth_disposition_e::invalid)
    );
    EXPECT_EQ(
      trace_word(invalid, base + gpu_trace::word_index(
        gpu_trace::record_word_e::subtitle_disposition)),
      static_cast<std::uint32_t>(gpu_trace::subtitle_disposition_e::abstention)
    );
    const auto mislabeled = canonical_gpu_trace_ring(
      frame,
      gpu_trace::submission_class_e::force_infer,
      cuda_conditional_graph::branch_e::reuse,
      false
    );
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(mislabeled, frame));
  }

  TEST(SbsDebugDumpGpuTraceTest, AuthenticatedOrdinaryReuseCarriesItsOwnSubtitleObservation) {
    const auto frame = gpu_trace_frame();
    auto reused = canonical_gpu_trace_ring(
      frame,
      gpu_trace::submission_class_e::gpu_undecided,
      cuda_conditional_graph::branch_e::reuse
    );
    const auto base = gpu_trace::record_base(0u);
    const auto flags = base + gpu_trace::word_index(gpu_trace::record_word_e::flags);
    const auto disposition =
      base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_disposition);
    EXPECT_EQ(
      trace_word(reused, base + gpu_trace::word_index(gpu_trace::record_word_e::depth_disposition)),
      static_cast<std::uint32_t>(gpu_trace::depth_disposition_e::reuse)
    );
    // The depth is kept; the mask network's child ran for this frame's text.
    EXPECT_EQ(trace_word(reused, disposition), static_cast<std::uint32_t>(
      gpu_trace::subtitle_disposition_e::optional_text_mask
    ));
    EXPECT_EQ(
      trace_word(reused, flags) &
        (gpu_trace::text_mask_record_submitted | gpu_trace::condition_executed |
         gpu_trace::subtitle_branch_gated),
      gpu_trace::subtitle_branch_gated
    );
    ASSERT_TRUE(dump_detail::gpu_trace_ring_is_canonical(reused, frame));

    const auto plane_state =
      base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_plane_begin);
    EXPECT_EQ(trace_word(reused, plane_state + v2::subtitle_plane_frame_offset), frame.matched_frame_id);
    auto held_plane_state = reused;
    set_trace_word(
      held_plane_state,
      plane_state + v2::subtitle_plane_frame_offset,
      static_cast<std::uint32_t>(frame.matched_frame_id - 1u)
    );
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(held_plane_state, frame))
      << "a reuse's plane state names its own frame, not the kept depth's";

    // A reuse whose mask network child did not run abstains, as an infer does.
    const auto abstained = canonical_gpu_trace_ring(
      frame,
      gpu_trace::submission_class_e::gpu_undecided,
      cuda_conditional_graph::branch_e::reuse,
      true,
      false
    );
    EXPECT_EQ(trace_word(abstained, disposition), static_cast<std::uint32_t>(
      gpu_trace::subtitle_disposition_e::abstention
    ));
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(abstained, frame));

    for (const std::uint32_t retired_or_wrong : {
           retired_held_disposition,
           static_cast<std::uint32_t>(gpu_trace::subtitle_disposition_e::abstention),
         }) {
      auto mislabeled = reused;
      set_trace_word(mislabeled, disposition, retired_or_wrong);
      EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(mislabeled, frame))
        << retired_or_wrong;
    }

    for (const auto forbidden_host_claim : {
           gpu_trace::text_mask_record_submitted, gpu_trace::condition_executed,
         }) {
      auto false_execution_proof = reused;
      set_trace_word(
        false_execution_proof, flags,
        trace_word(reused, flags) | forbidden_host_claim
      );
      EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(
        false_execution_proof, frame
      ));
    }

    auto relabeled = reused;
    set_trace_word(
      relabeled, disposition,
      static_cast<std::uint32_t>(gpu_trace::subtitle_disposition_e::invalid)
    );
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(relabeled, frame));
  }

  TEST(SbsDebugDumpGpuTraceTest, ReuseSubtitleTupleIsItsOwnAfterAPriorRecord) {
    const auto frame = gpu_trace_frame();
    // `held` is the two-record ring: the prior frame's inferred record, then this frame's reuse.
    auto held = canonical_gpu_trace_ring(
      frame,
      gpu_trace::submission_class_e::gpu_undecided,
      cuda_conditional_graph::branch_e::reuse
    );
    auto prior_frame = frame;
    --prior_frame.matched_frame_id;
    --prior_frame.matched_observation_timestamp_us;
    const auto prior = canonical_gpu_trace_ring(prior_frame);
    const auto current_base = gpu_trace::record_base(0u);
    const auto oldest_base = gpu_trace::record_base(gpu_trace::capacity - 1u);
    std::memcpy(
      held.data() + oldest_base * sizeof(std::uint32_t),
      prior.data() + current_base * sizeof(std::uint32_t),
      gpu_trace::record_word_count * sizeof(std::uint32_t)
    );
    set_trace_word(
      held,
      oldest_base + gpu_trace::word_index(gpu_trace::record_word_e::sequence_low),
      1u
    );
    set_trace_word(
      held,
      current_base + gpu_trace::word_index(gpu_trace::record_word_e::sequence_low),
      2u
    );
    set_trace_word(
      held, gpu_trace::word_index(gpu_trace::header_word_e::next_sequence_low), 3u
    );
    set_trace_word(
      held, gpu_trace::word_index(gpu_trace::header_word_e::next_slot), 1u
    );
    set_trace_word(
      held, gpu_trace::word_index(gpu_trace::header_word_e::committed_count), 2u
    );
    ASSERT_TRUE(dump_detail::gpu_trace_ring_is_canonical(held, frame));

    auto changed = held;
    const auto current_plane_state = current_base + gpu_trace::word_index(
      gpu_trace::record_word_e::subtitle_plane_begin
    );
    const auto current_condition = current_base + gpu_trace::word_index(
      gpu_trace::record_word_e::subtitle_condition_begin
    );
    const auto changed_target = trace_word(changed, current_plane_state + v2::subtitle_plane_adaptive_offset + 3u) ^ 1u;
    set_trace_word(changed, current_plane_state + v2::subtitle_plane_adaptive_offset + 3u, changed_target);
    set_trace_word(changed, current_condition + 5u, changed_target);
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(changed, frame))
      << "a reuse observes its own text: its plane need not equal the prior record's";

    // The retired shape: the reuse row repeats the prior record's plane state and condition.
    auto repeated = held;
    const auto prior_plane_state = oldest_base + gpu_trace::word_index(
      gpu_trace::record_word_e::subtitle_plane_begin
    );
    const auto prior_condition = oldest_base + gpu_trace::word_index(
      gpu_trace::record_word_e::subtitle_condition_begin
    );
    for (std::size_t index = 0u; index < gpu_trace::subtitle_plane_word_count; ++index) {
      set_trace_word(repeated, current_plane_state + index, trace_word(held, prior_plane_state + index));
    }
    for (std::size_t index = 0u; index < gpu_trace::subtitle_condition_word_count; ++index) {
      set_trace_word(repeated, current_condition + index, trace_word(held, prior_condition + index));
    }
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(repeated, frame));
    auto relabeled = repeated;
    set_trace_word(
      relabeled,
      current_base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_disposition),
      retired_held_disposition
    );
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(relabeled, frame))
      << "no authenticated receipt is classified as the retired held value";
  }

  TEST(SbsDebugDumpGpuTraceTest, JsonSerializerPublishesBranchGatedObservationSemantics) {
    const models::host_sbs_gpu_trace_provenance_t provenance {
      .source_closure_schema = models::host_sbs_shader_cache::source_closure_schema,
      .source_compile_flags = models::host_sbs_shader_cache::shader_compile_flags,
      .source_macro_count = 0u,
      .source_closure_sha256 = std::string {
        models::host_sbs_shader_cache::gpu_trace_source_closure_sha256
      },
    };
    const auto contract = nlohmann::json::parse(
      dump_detail::gpu_trace_contract_json(provenance)
    );
    EXPECT_EQ(contract.at("schema"), 7u);
    EXPECT_EQ(contract.at("decoded_trace_schema"), 9u);
    // The retired value keeps its number out of use: it has no name, and the values around it
    // are not renumbered.
    EXPECT_EQ(
      contract.at("enums").at("subtitle_disposition"),
      (nlohmann::json {{"suppressed", 0u}, {"optional_text_mask", 1u}, {"abstention", 2u}, {"invalid", 6u}})
    );
    EXPECT_EQ(
      contract.at("enums").at("retired_subtitle_disposition_values"),
      nlohmann::json::array({retired_held_disposition})
    );
    for (const auto section : {"subtitle_plane", "subtitle_condition"}) {
      EXPECT_EQ(
        contract.at("record_sections").at(section).at("validity").get<std::string>().find("held_with_depth"),
        std::string::npos
      ) << section;
    }
    EXPECT_EQ(
      contract.at("enums").at("flags").at("subtitle_branch_gated"),
      gpu_trace::subtitle_branch_gated
    );

    const auto frame = gpu_trace_frame();
    const auto reused = nlohmann::json::parse(dump_detail::gpu_trace_decoded_json(
      canonical_gpu_trace_ring(
        frame,
        gpu_trace::submission_class_e::gpu_undecided,
        cuda_conditional_graph::branch_e::reuse
      ),
      frame
    ));
    // A reuse's record reads like an infer's: its observation executed for its own frame.
    const auto &reuse_record = reused.at("records").at(0u);
    EXPECT_EQ(reuse_record.at("depth_disposition").at("value"),
              static_cast<std::uint32_t>(gpu_trace::depth_disposition_e::reuse));
    EXPECT_EQ(reuse_record.at("subtitle_disposition").at("name"), "optional-text-mask");
    EXPECT_TRUE(reuse_record.at("flags").at("subtitle_branch_gated"));
    EXPECT_TRUE(reuse_record.at("flags").at("condition_executed"));
    EXPECT_FALSE(reuse_record.at("flags").at("condition_executed_host_proven"));
    EXPECT_EQ(reused.at("schema"), 9u);
    EXPECT_FALSE(reuse_record.at("subtitle_condition").contains("held_with_depth"));
    EXPECT_TRUE(reuse_record.at("subtitle_condition").at("executed"));
    EXPECT_TRUE(reuse_record.at("subtitle_condition").at("active"));
    EXPECT_EQ(reuse_record.at("subtitle_plane").at("frame_id"), frame.matched_frame_id);

    const auto inferred = nlohmann::json::parse(dump_detail::gpu_trace_decoded_json(
      canonical_gpu_trace_ring(
        frame,
        gpu_trace::submission_class_e::gpu_undecided,
        cuda_conditional_graph::branch_e::infer
      ),
      frame
    ));
    const auto &infer_record = inferred.at("records").at(0u);
    EXPECT_TRUE(infer_record.at("flags").at("subtitle_branch_gated"));
    EXPECT_TRUE(infer_record.at("flags").at("condition_executed"));
    EXPECT_FALSE(infer_record.at("flags").at("condition_executed_host_proven"));
    EXPECT_FALSE(infer_record.at("subtitle_condition").contains("held_with_depth"));
    EXPECT_TRUE(infer_record.at("subtitle_condition").at("executed"));
    EXPECT_TRUE(infer_record.at("subtitle_condition").at("active"));
    const auto &adaptive = infer_record.at("subtitle_plane").at("adaptive");
    EXPECT_EQ(adaptive.at("current_entry_requirement_level"), adaptive.at("current_level"));
    EXPECT_FALSE(adaptive.contains("retreat_time_constant_ms"));
    for (const auto key : {"approach_since_us", "retreat_since_us", "approach_level", "retreat_level"})
      EXPECT_EQ(adaptive.at(key), 0u) << key;
  }

  TEST(SbsDebugDumpGpuTraceTest, EmptyAndInvalidProbeRequireFreshInactiveScp4) {
    const auto frame = gpu_trace_frame();
    const auto canonical = canonical_gpu_trace_ring(frame);
    const auto base = gpu_trace::record_base(0u);
    const auto plane = base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_plane_begin);
    const auto condition = base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_condition_begin);
    auto inactive = canonical;
    set_trace_word(inactive, plane + v2::subtitle_plane_flags_word, 0u);
    set_trace_word(inactive, plane + v2::subtitle_plane_current_slot_mask_word, 0u);
    for (std::size_t index = 2u; index < v2::subtitle_condition_param_word_count; ++index)
      set_trace_word(inactive, condition + index, 0u);
    ASSERT_TRUE(dump_detail::gpu_trace_ring_is_canonical(inactive, frame));
    auto missing_schema = inactive;
    set_trace_word(missing_schema, condition, 0u);
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(missing_schema, frame));
    auto stale_payload = inactive;
    set_trace_word(stale_payload, condition + 2u, 1u);
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(stale_payload, frame));
    auto invalid_probe = canonical;
    set_trace_word(invalid_probe, plane + v2::subtitle_plane_adaptive_offset + 13u, 100u);
    set_trace_word(invalid_probe, plane + v2::subtitle_plane_adaptive_offset + 15u, 1u);
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(invalid_probe, frame))
      << "a scene sample that is not a number cannot leave the condition active";
    for (std::size_t index = 2u; index < v2::subtitle_condition_param_word_count; ++index)
      set_trace_word(invalid_probe, condition + index, 0u);
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(invalid_probe, frame));
  }

  TEST(SbsDebugDumpGpuTraceTest, NewEmptyClearsHiddenPlaneWhileRepeatedClockCanHoldIt) {
    const auto previous = gpu_trace_frame();
    auto current = previous;
    ++current.matched_frame_id;
    current.matched_observation_timestamp_us += 33333u;
    const auto make_ring = [&](const platf::sbs_debug::frame &now, bool two_records, float hidden) {
      auto ring = canonical_gpu_trace_ring(now);
      const auto first_base = gpu_trace::record_base(0u);
      const auto current_base = gpu_trace::record_base(two_records ? 1u : 0u);
      if (two_records) {
        const auto older = canonical_gpu_trace_ring(previous);
        std::memcpy(ring.data() + current_base * sizeof(std::uint32_t),
          ring.data() + first_base * sizeof(std::uint32_t), gpu_trace::record_word_count * sizeof(std::uint32_t));
        std::memcpy(ring.data() + first_base * sizeof(std::uint32_t),
          older.data() + first_base * sizeof(std::uint32_t), gpu_trace::record_word_count * sizeof(std::uint32_t));
        set_trace_word(ring, current_base + gpu_trace::word_index(gpu_trace::record_word_e::sequence_low), 2u);
        set_trace_word(ring, gpu_trace::word_index(gpu_trace::header_word_e::next_sequence_low), 3u);
        set_trace_word(ring, gpu_trace::word_index(gpu_trace::header_word_e::next_slot), 2u);
        set_trace_word(ring, gpu_trace::word_index(gpu_trace::header_word_e::committed_count), 2u);
      }
      auto empty = current_subtitle_plane(now, false);
      empty[v2::subtitle_plane_adaptive_offset + 3u] = std::bit_cast<std::uint32_t>(hidden);
      const auto plane = current_base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_plane_begin);
      std::memcpy(ring.data() + plane * sizeof(std::uint32_t), empty.data(), sizeof(empty));
      const auto condition = current_base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_condition_begin);
      for (std::size_t word = 2u; word < v2::subtitle_condition_param_word_count; ++word)
        set_trace_word(ring, condition + word, 0u);
      return ring;
    };
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(make_ring(current, true, 0.0f), current));
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(make_ring(current, true, .01f), current))
      << "proven genuinely newer empty cannot retain hidden appliedplane";
    auto duplicate_clock = current;
    duplicate_clock.matched_observation_timestamp_us = previous.matched_observation_timestamp_us;
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(make_ring(duplicate_clock, true, .01f), duplicate_clock))
      << "same-clock fault holds hiddenstate; it is not a genuine emptyadvance";
    auto reset = current; reset.input_domain_reset = true;
    EXPECT_FALSE(dump_detail::gpu_trace_ring_is_canonical(make_ring(reset, false, .01f), reset));
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(make_ring(reset, false, 0.0f), reset));
  }

  TEST(SbsDebugDumpGpuTraceTest, WrappedChronologyAndSuppressedFrozenSectionsValidate) {
    const auto frame = gpu_trace_frame();
    auto wrapped = canonical_gpu_trace_ring(frame);
    const auto template_base = gpu_trace::record_base(0u);
    const auto oldest_base = gpu_trace::record_base(gpu_trace::capacity - 1u);
    std::vector<std::uint8_t> record(
      gpu_trace::record_word_count * sizeof(std::uint32_t)
    );
    std::memcpy(
      record.data(),
      wrapped.data() + template_base * sizeof(std::uint32_t),
      record.size()
    );
    std::memcpy(
      wrapped.data() + oldest_base * sizeof(std::uint32_t),
      record.data(),
      record.size()
    );
    set_trace_word(
      wrapped,
      oldest_base + gpu_trace::word_index(gpu_trace::record_word_e::sequence_low),
      500u
    );
    set_trace_word(
      wrapped,
      template_base + gpu_trace::word_index(gpu_trace::record_word_e::sequence_low),
      501u
    );
    set_trace_word(
      wrapped, gpu_trace::word_index(gpu_trace::header_word_e::next_sequence_low), 502u
    );
    set_trace_word(
      wrapped, gpu_trace::word_index(gpu_trace::header_word_e::next_slot), 1u
    );
    set_trace_word(
      wrapped, gpu_trace::word_index(gpu_trace::header_word_e::committed_count), 2u
    );
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(wrapped, frame));

    auto reset_frame = frame;
    reset_frame.input_domain_reset = true;
    auto suppressed = canonical_gpu_trace_ring(
      reset_frame,
      gpu_trace::submission_class_e::gpu_undecided,
      cuda_conditional_graph::branch_e::reuse
    );
    const auto base = gpu_trace::record_base(0u);
    constexpr std::uint64_t token = 0x1020304050607080ull;
    const auto request = cuda_conditional_graph::make_request(
      token, cuda_conditional_graph::work_flag_e::none
    );
    const auto receipt = cuda_conditional_graph::resolve_proposal(
      cuda_conditional_graph::make_proposal(
        cuda_conditional_graph::branch_e::reuse, token
      ),
      request,
      false
    );
    const auto transaction = base + gpu_trace::word_index(
      gpu_trace::record_word_e::transaction_begin
    );
    std::memcpy(
      suppressed.data() + transaction * sizeof(std::uint32_t),
      &receipt,
      sizeof(receipt)
    );
    std::memcpy(
      suppressed.data() + (transaction + 8u) * sizeof(std::uint32_t),
      &request,
      sizeof(request)
    );
    set_trace_word(
      suppressed,
      base + gpu_trace::word_index(gpu_trace::record_word_e::expected_work),
      0u
    );
    set_trace_word(
      suppressed,
      base + gpu_trace::word_index(gpu_trace::record_word_e::subtitle_disposition),
      static_cast<std::uint32_t>(gpu_trace::subtitle_disposition_e::suppressed)
    );
    set_trace_word(
      suppressed,
      base + gpu_trace::word_index(gpu_trace::record_word_e::flags),
      gpu_trace::input_domain_reset | gpu_trace::subtitle_suppressed
    );
    set_trace_word(
      suppressed,
      base + gpu_trace::word_index(gpu_trace::record_word_e::host_subtitle_outcome),
      static_cast<std::uint32_t>(gpu_trace::host_subtitle_outcome_e::suppressed)
    );
    const auto plane_state = base + gpu_trace::word_index(
      gpu_trace::record_word_e::subtitle_plane_begin
    );
    const auto condition = base + gpu_trace::word_index(
      gpu_trace::record_word_e::subtitle_condition_begin
    );
    set_trace_word(suppressed, plane_state, 0xffffffffu);
    set_trace_word(suppressed, plane_state + 2u, 0xffffffffu);
    set_trace_word(suppressed, condition, 0xffffffffu);
    EXPECT_TRUE(dump_detail::gpu_trace_ring_is_canonical(suppressed, reset_frame))
      << "explicit suppression remains distinct even when depth authentically reuses";
  }

  TEST(SbsDebugDumpAsyncTest, ReleasingSessionDoesNotWaitForPublication) {
    auto state = dump_detail::publication_state::create();
    std::weak_ptr<dump_detail::publication_state> weak_state = state;

    std::promise<void> started_promise;
    auto started = started_promise.get_future();
    std::promise<void> release_promise;
    auto release = release_promise.get_future().share();
    std::promise<void> finished_promise;
    auto finished = finished_promise.get_future();

    ASSERT_TRUE(state->enqueue([&started_promise, release, &finished_promise] {
      started_promise.set_value();
      release.wait();
      finished_promise.set_value();
    }));
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);

    const auto begin = std::chrono::steady_clock::now();
    state.reset();
    const auto release_duration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - begin
    ).count();
    EXPECT_LT(release_duration_ms, 250);
    EXPECT_FALSE(weak_state.expired());

    release_promise.set_value();
    ASSERT_EQ(finished.wait_for(2s), std::future_status::ready);
  }

  TEST(SbsDebugDumpAsyncTest, SingleFlightRecoversAfterCompletionAndException) {
    auto state = dump_detail::publication_state::create();
    std::promise<void> started_promise;
    auto started = started_promise.get_future();
    std::promise<void> release_promise;
    auto release = release_promise.get_future().share();

    ASSERT_TRUE(state->enqueue([&started_promise, release] {
      started_promise.set_value();
      release.wait();
    }));
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(state->busy());
    EXPECT_FALSE(state->enqueue([] {}));

    release_promise.set_value();
    ASSERT_TRUE(state->wait_idle_for(2s));
    EXPECT_FALSE(state->busy());

    ASSERT_TRUE(state->enqueue([] { throw 7; }));
    EXPECT_TRUE(state->wait_idle_for(2s));
    EXPECT_FALSE(state->busy());
  }

  TEST(SbsDebugDumpAsyncTest, CancellationEpochRejectsAnOlderFailure) {
    auto state = dump_detail::publication_state::create();
    auto button = std::make_shared<std::atomic<bool>>(false);
    const auto old_token = state->allow_retries_and_token();

    std::promise<void> started_promise;
    auto started = started_promise.get_future();
    std::promise<void> release_promise;
    auto release = release_promise.get_future().share();
    std::promise<bool> rearmed_promise;
    auto rearmed = rearmed_promise.get_future();
    ASSERT_TRUE(state->enqueue(
      [state, button, old_token, &started_promise, release, &rearmed_promise] {
        started_promise.set_value();
        release.wait();
        rearmed_promise.set_value(
          state->record_publication_failure(old_token, true, true, button)
        );
      }
    ));
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);

    state->cancel_retries(button);
    const auto new_token = state->allow_retries_and_token();
    EXPECT_NE(new_token, old_token);
    release_promise.set_value();

    ASSERT_EQ(rearmed.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(rearmed.get());
    ASSERT_TRUE(state->wait_idle_for(2s));
    EXPECT_FALSE(button->load());
    EXPECT_FALSE(state->take_publication_failed());
    EXPECT_FALSE(state->take_file_retry_pending());
  }

  TEST(SbsDebugDumpAsyncTest, CurrentFailureRearmsExactlyOnceAndSuccessDoesNot) {
    auto state = dump_detail::publication_state::create();
    auto button = std::make_shared<std::atomic<bool>>(false);
    const auto token = state->allow_retries_and_token();

    ASSERT_TRUE(state->record_publication_failure(token, true, true, button));
    EXPECT_TRUE(button->exchange(false));
    EXPECT_TRUE(state->take_publication_failed());
    EXPECT_FALSE(state->take_publication_failed());
    EXPECT_TRUE(state->take_file_retry_pending());
    EXPECT_FALSE(state->take_file_retry_pending());

    std::promise<void> success_promise;
    auto success = success_promise.get_future();
    ASSERT_TRUE(state->enqueue([&success_promise] { success_promise.set_value(); }));
    ASSERT_EQ(success.wait_for(2s), std::future_status::ready);
    ASSERT_TRUE(state->wait_idle_for(2s));
    EXPECT_FALSE(button->load());
    EXPECT_FALSE(state->take_publication_failed());
    EXPECT_FALSE(state->take_file_retry_pending());
  }

  TEST(SbsDebugDumpAsyncTest, ButtonGuardPreservesALaterClick) {
    auto button = std::make_shared<std::atomic<bool>>(true);
    {
      dump_detail::button_request_guard request(button);
      ASSERT_TRUE(request.consumed());
      EXPECT_FALSE(button->load());
      button->store(true);
      request.commit();
    }
    EXPECT_TRUE(button->load());

    button->store(true);
    {
      dump_detail::button_request_guard request(button);
      ASSERT_TRUE(request.consumed());
      EXPECT_FALSE(button->load());
      // An uncommitted validation/capture/enqueue failure restores the consumed click.
    }
    EXPECT_TRUE(button->load());
  }

  TEST(SbsDebugDumpAsyncTest, LatchedButtonWakesRetainedSource) {
    platf::sbs_debug::dumper dumper;
    auto button = std::make_shared<std::atomic<bool>>(false);
    dumper.set_button_request(button);

    EXPECT_FALSE(dumper.needs_conversion_poll());
    button->store(true, std::memory_order_release);
    EXPECT_TRUE(dumper.needs_conversion_poll());

    dumper.cancel_pending_request();
    EXPECT_FALSE(dumper.needs_conversion_poll());
  }

  TEST(SbsDebugDumpAsyncTest, ExistingFileTriggerWakesRetainedSource) {
    scoped_dump_trigger_environment environment;
    ASSERT_TRUE(environment.ready());

    platf::sbs_debug::dumper dumper;
    EXPECT_TRUE(dumper.needs_conversion_poll());
  }

  TEST(SbsDebugDumpAsyncTest, DiagnosticsDisabledAllowsManualDumpWithoutFilePolling) {
    scoped_dump_trigger_environment environment;
    ASSERT_TRUE(environment.ready());
    config::sunshine.diagnostics_enabled = false;

    platf::sbs_debug::dumper dumper;
    auto button = std::make_shared<std::atomic<bool>>(false);
    dumper.set_button_request(button);

    // The fixture creates a file trigger, but diagnostics-off must leave it dormant.
    EXPECT_FALSE(dumper.needs_conversion_poll());
    EXPECT_FALSE(dumper.snapshot_requested());

    ASSERT_TRUE(stream::sbs_debug_dump_request_allowed(video::SBS_AI, (bool) button));
    button->store(true, std::memory_order_release);
    EXPECT_TRUE(dumper.needs_conversion_poll());
    EXPECT_TRUE(dumper.snapshot_requested());

    dumper.cancel_pending_request();
    EXPECT_FALSE(button->load());
    EXPECT_FALSE(dumper.needs_conversion_poll());
    EXPECT_FALSE(dumper.snapshot_requested());
  }

  TEST(SbsDebugDumpAsyncTest, CollectionChunksAreBoundedAlignedAndComplete) {
    constexpr std::size_t alignment = sizeof(float);
    static_assert(dump_detail::cpu_collection_byte_budget == 64u * 1024u * 1024u);
    constexpr std::size_t representative_4k_dump_bytes = 393u * 1024u * 1024u;
    std::size_t remaining = representative_4k_dump_bytes;
    std::size_t copied = 0;
    unsigned polls = 0;
    while (remaining != 0) {
      const std::size_t chunk = dump_detail::bounded_collection_chunk_bytes(
        remaining,
        alignment,
        dump_detail::cpu_collection_byte_budget,
        true
      );
      ASSERT_NE(chunk, 0u);
      EXPECT_EQ(chunk % alignment, 0u);
      EXPECT_LE(chunk, dump_detail::cpu_collection_byte_budget);
      copied += chunk;
      remaining -= chunk;
      ++polls;
    }
    EXPECT_EQ(copied, representative_4k_dump_bytes);
    EXPECT_EQ(polls, 7u);
    EXPECT_LT(polls, 99u);  // The former 4 MiB budget needed about 99 polls.
  }

  TEST(SbsDebugDumpAsyncTest, WideTextureRowGetsOneEmptyPollOvershoot) {
    constexpr std::size_t wide_row =
      dump_detail::cpu_collection_byte_budget + 256u;
    EXPECT_EQ(
      dump_detail::bounded_collection_chunk_bytes(
        wide_row * 2u,
        wide_row,
        dump_detail::cpu_collection_byte_budget,
        true
      ),
      wide_row
    );
    EXPECT_EQ(
      dump_detail::bounded_collection_chunk_bytes(
        wide_row * 2u,
        wide_row,
        dump_detail::cpu_collection_byte_budget,
        false
      ),
      0u
    );
    EXPECT_EQ(
      dump_detail::bounded_collection_chunk_bytes(7u, 4u, 4u, true),
      0u
    );
  }

  TEST(SbsDebugDumpAsyncTest, PlaneStateBelongsToItsFrameAndProtectsPixelsNotLines) {
    const auto frame = subtitle_frame({0u, 0u, 770u, 434u}, 1920u, 1080u);
    const auto plane = protected_subtitle_plane(frame);
    ASSERT_TRUE(plane_state_matches_frame(plane, frame));
    for (const auto index : {v2::subtitle_plane_frame_offset, v2::subtitle_plane_analysis_generation_offset,
        v2::subtitle_plane_observation_timestamp_offset, v2::subtitle_plane_source_extent_offset,
        v2::subtitle_plane_field_extent_offset,
        // The two reserved words after the field extent.
        v2::subtitle_plane_field_extent_offset + 2u, v2::subtitle_plane_field_extent_offset + 3u,
        v2::subtitle_plane_content_offset, v2::subtitle_plane_identity_reserved_word,
        v2::subtitle_plane_history_reset_mask_word, v2::subtitle_plane_warmup_word,
        v2::subtitle_plane_reserved_offset}) {
      auto corrupt = plane; corrupt[index] ^= 1u;
      EXPECT_FALSE(plane_state_matches_frame(corrupt, frame)) << index;
    }
    for (const auto index : {0u, 1u}) {
      auto corrupt = plane; corrupt[index] ^= 1u;
      EXPECT_FALSE(plane_state_matches_frame(corrupt, frame)) << index;
    }
    auto short_state = word_bytes(plane);
    short_state.pop_back();
    EXPECT_FALSE(dump_detail::subtitle_plane_state_matches_frame(short_state, frame));

    // One word says whether a pixel is protected; it is zero or one.
    for (const auto more_than_one : {2u, 3u, 255u}) {
      auto corrupt = plane;
      corrupt[v2::subtitle_plane_current_slot_mask_word] = more_than_one;
      EXPECT_FALSE(plane_state_matches_frame(corrupt, frame)) << more_than_one;
    }
    // A usable observation can protect nothing; an unusable one cannot protect anything.
    EXPECT_TRUE(plane_state_matches_frame(current_subtitle_plane(frame, false), frame));
    auto unusable = plane;
    unusable[v2::subtitle_plane_flags_word] = 0u;
    EXPECT_FALSE(plane_state_matches_frame(unusable, frame));
    unusable[v2::subtitle_plane_current_slot_mask_word] = 0u;
    EXPECT_TRUE(plane_state_matches_frame(unusable, frame));
    auto unknown_flag = plane;
    unknown_flag[v2::subtitle_plane_flags_word] |= 2u;
    EXPECT_FALSE(plane_state_matches_frame(unknown_flag, frame));

    auto other_frame = frame;
    ++other_frame.matched_frame_id;
    EXPECT_FALSE(plane_state_matches_frame(plane, other_frame));
    other_frame = frame;
    ++other_frame.matched_observation_timestamp_us;
    EXPECT_FALSE(plane_state_matches_frame(plane, other_frame));
  }

  TEST(SbsDebugDumpAsyncTest, PlaneStateCountsAreSourcePixelsOfTheWholePicture) {
    const auto frame = subtitle_frame({0u, 0u, 770u, 434u}, 1920u, 1080u);
    constexpr auto a = v2::subtitle_plane_adaptive_offset;
    constexpr std::uint32_t field_cells = 770u * 434u;
    constexpr std::uint32_t source_pixels = 1920u * 1080u;
    // More protected pixels than the field has cells, up to every pixel of the picture.
    EXPECT_TRUE(plane_state_matches_frame(protected_subtitle_plane(frame, field_cells + 1u), frame));
    EXPECT_TRUE(plane_state_matches_frame(protected_subtitle_plane(frame, source_pixels), frame));
    EXPECT_FALSE(plane_state_matches_frame(protected_subtitle_plane(frame, source_pixels + 1u), frame));

    auto plane = protected_subtitle_plane(frame, 1000u);
    plane[a + 14u] = 200u;  // a fifth of the protected pixels is still within the limit
    EXPECT_TRUE(plane_state_matches_frame(plane, frame));
    plane[a + 14u] = 201u;
    EXPECT_FALSE(plane_state_matches_frame(plane, frame)) << "past a fifth the capped flag is required";
    plane[a + 1u] |= 4u;
    EXPECT_TRUE(plane_state_matches_frame(plane, frame));
    plane[a + 14u] = 1001u;
    EXPECT_FALSE(plane_state_matches_frame(plane, frame)) << "no more conflicts than protected pixels";

    // A fiftieth of the picture's source pixels is the other limit.
    plane = protected_subtitle_plane(frame, source_pixels);
    plane[a + 14u] = source_pixels / 50u;
    EXPECT_TRUE(plane_state_matches_frame(plane, frame));
    ++plane[a + 14u];
    EXPECT_FALSE(plane_state_matches_frame(plane, frame));
    plane[a + 1u] |= 4u;
    EXPECT_TRUE(plane_state_matches_frame(plane, frame));

    plane = protected_subtitle_plane(frame, 1000u);
    plane[a + 15u] = 1000u;
    EXPECT_TRUE(plane_state_matches_frame(plane, frame));
    plane[a + 15u] = 1001u;
    EXPECT_FALSE(plane_state_matches_frame(plane, frame)) << "no more unusable samples than protected pixels";
  }

  TEST(SbsDebugDumpAsyncTest, PlaneStateOfVerticallyPaddedContentKeepsItsReservedWordsZero) {
    const auto frame = subtitle_frame({0u, 0u, 770u, 433u}, 2536u, 1427u);
    ASSERT_TRUE(models::subtitle_analysis_field_valid(
      frame.depth_input_region.width(), frame.depth_input_region.height(),
      {frame.model_width, frame.model_height}, frame.depth_input_region.tensor_content
    ));

    const auto plane = current_subtitle_plane(frame, false);
    EXPECT_TRUE(plane_state_matches_frame(plane, frame));

    // The words after the field extent once held a row interval of the field. They are
    // reserved: neither that interval nor any other value is accepted in them.
    for (const auto &rows : {std::array {324u, 429u}, std::array {325u, 430u}, std::array {0u, 434u}, std::array {1u, 0u}}) {
      auto changed = plane;
      changed[v2::subtitle_plane_field_extent_offset + 2u] = rows[0];
      changed[v2::subtitle_plane_field_extent_offset + 3u] = rows[1];
      EXPECT_FALSE(plane_state_matches_frame(changed, frame)) << rows[0] << ".." << rows[1];
    }
  }


  TEST(SbsDebugDumpAsyncTest, NativeAdaptiveUiAuthenticatesHostCapAndRejectsOtherModes) {
    constexpr models::depth_tensor_content_rect_t content {0u, 0u, 770u, 434u};
    auto frame = subtitle_frame(content, 3840u, 2160u);
    frame.parallax_v2_joint_plane_mode = 3u;
    frame.parallax_v2_requested_gain = 0.0065625f;
    ASSERT_TRUE(models::subtitle_analysis_field_valid(
      frame.depth_input_region.width(), frame.depth_input_region.height(),
      {frame.field_width, frame.field_height}, content));
    auto plane_state = current_subtitle_plane(frame, false, false);
    constexpr auto a = v2::subtitle_plane_adaptive_offset;
    plane_state[a] = 1u;
    plane_state[a + 1u] = 8u;
    plane_state[a + 4u] = 1234u;
    const auto cap = std::bit_cast<std::uint32_t>(v2::direct_container_limit);
    plane_state[a + 12u] = cap;
    ASSERT_TRUE(plane_state_matches_frame(plane_state, frame));
    for (const auto wrong_cap : {cap - 1u, cap + 1u, 0x7fc00000u, 0x7f800000u}) {
      plane_state[a + 12u] = wrong_cap;
      EXPECT_FALSE(plane_state_matches_frame(plane_state, frame));
    }
    plane_state[a + 12u] = cap;
    const auto maximum_level = (frame.depth_input_region.width() + 99u) / 100u;
    plane_state[a + 2u] = maximum_level;
    plane_state[a + 3u] = cap;  // Current goal and presentation each remain within their own range.
    EXPECT_TRUE(plane_state_matches_frame(plane_state, frame));
    ++plane_state[a + 2u];
    EXPECT_FALSE(plane_state_matches_frame(plane_state, frame));
    plane_state[a + 2u] = 0u;
    for (const auto mode : {0u, 1u, 2u, 4u}) {
      auto wrong_mode = frame;
      wrong_mode.parallax_v2_joint_plane_mode = mode;
      EXPECT_FALSE(plane_state_matches_frame(plane_state, wrong_mode));
    }
    // Depth strength is independent of the full Host UI representation guard.
    frame.parallax_v2_requested_gain = 0.03f;
    EXPECT_TRUE(plane_state_matches_frame(plane_state, frame));
    for (const auto gain : {0.0f, -0.001f, std::numeric_limits<float>::infinity(),
           std::numeric_limits<float>::quiet_NaN()}) {
      auto wrong_gain = frame;
      wrong_gain.parallax_v2_requested_gain = gain;
      EXPECT_FALSE(plane_state_matches_frame(plane_state, wrong_gain));
    }
    // The capped-conflict bit must agree with the observed top-candidate counters.
    plane_state[a + 13u] = 100u;
    plane_state[a + 14u] = 21u;
    EXPECT_FALSE(plane_state_matches_frame(plane_state, frame));
    plane_state[a + 1u] |= 4u;
    EXPECT_TRUE(plane_state_matches_frame(plane_state, frame));
  }

  TEST(SbsDebugDumpAsyncTest, CurrentGoalAllowsSlewedPresentationWithinAuthenticatedRange) {
    constexpr models::depth_tensor_content_rect_t content {0u, 0u, 770u, 434u};
    // The former8/W floor boundaries are deliberate regression inputs. Contract124
    // allows presentation below the current goal without weakening range authentication.
    struct example_t { std::uint32_t width, height, lower_bits; };
    for (const auto example : {example_t {854u, 480u, 0x3c197ae7u},
           example_t {2536u, 1427u, 0x3b4ebcf8u}, example_t {1920u, 1080u, 0x3b888888u}}) {
      SCOPED_TRACE(example.width);
      auto frame = subtitle_frame(content, example.width, example.height);
      ASSERT_TRUE(models::subtitle_analysis_field_valid(example.width, example.height,
        {frame.field_width, frame.field_height}, content));
      auto plane = current_subtitle_plane(frame, true);
      constexpr auto a = v2::subtitle_plane_adaptive_offset;
      plane[a + 2u] = 2u;
      plane[a + 1u] |= v2::subtitle_plane_adaptive_presented_flag;
      plane[a + 3u] = example.lower_bits;
      EXPECT_TRUE(plane_state_matches_frame(plane, frame));
      --plane[a + 3u];
      EXPECT_TRUE(plane_state_matches_frame(plane, frame));
      plane[a + 3u] = std::bit_cast<std::uint32_t>(20.0f / example.width);
      EXPECT_TRUE(plane_state_matches_frame(plane, frame))
        << "a filtered presentation may also remain above a falling current goal";
      plane[a + 2u] = (example.width + 99u) / 100u;
      plane[a + 3u] = std::bit_cast<std::uint32_t>(v2::direct_container_limit);
      EXPECT_TRUE(plane_state_matches_frame(plane, frame));
      --plane[a + 3u];
      EXPECT_TRUE(plane_state_matches_frame(plane, frame))
        << "the goal can be the cap while current presentation is still catching up";
      for (const auto invalid : {std::bit_cast<std::uint32_t>(-0.001f),
             std::bit_cast<std::uint32_t>(0.05f), 0x7fc00000u}) {
        plane[a + 3u] = invalid;
        EXPECT_FALSE(plane_state_matches_frame(plane, frame));
      }
    }
  }

  TEST(SbsDebugDumpAsyncTest, AllRetiredUiDwellFlagsAndWordsAreRejected) {
    constexpr models::depth_tensor_content_rect_t content {0u, 0u, 770u, 434u};
    const auto frame = subtitle_frame(content, 1920u, 1080u);
    const auto canonical = current_subtitle_plane(frame, false);
    ASSERT_TRUE(plane_state_matches_frame(canonical, frame));
    constexpr auto a = v2::subtitle_plane_adaptive_offset;
    const std::array<std::pair<std::uint32_t, std::uint32_t>, 8u> retired {{
      {1u, 1u}, {1u, 2u}, {6u, 1u}, {7u, 1u}, {8u, 1u}, {9u, 1u}, {10u, 1u}, {11u, 1u}}};
    for (const auto &[word, value] : retired) {
        SCOPED_TRACE(word);
        SCOPED_TRACE(value);
      auto corrupt = canonical; corrupt[a + word] |= value;
      EXPECT_FALSE(plane_state_matches_frame(corrupt, frame));
    }
  }

  TEST(SbsDebugDumpAsyncTest, NativeAdaptiveStateSerializationAdmitsStartupAndDisarmedFlatTuples) {
    auto frame = gpu_trace_frame();
    frame.parallax_v2_joint_plane_mode = 3u;
    frame.parallax_v2_raw_coordinate_scale = 2.25f;
    frame.parallax_v2_requested_pop_strength = 1.75f;
    frame.parallax_v2_requested_gain = v2::requested_gain_for_config(1.75f);
    std::vector<float> stats {2.0f, 0.5f, 1.0f, 4.0f, 16.0f, 16.0f, 1.0f, 0.0f};
    stats.resize(v2::frame_stats_float_count, 0.0f);
    stats[v2::frame_stat_percentile_low] = 1.0f;
    stats[v2::frame_stat_percentile_high] = 4.0f;
    stats[v2::frame_stat_percentile_valid] = 1.0f;
    stats[v2::frame_stat_percentile_bin_width] = 3.0f / 256.0f;
    v2::state_words_t words {};
    words[v2::container_scale] = std::bit_cast<std::uint32_t>(1.0f);
    words[v2::contract_tag_bits] = v2::contract_tag;
    words[v2::joint_plane_mode_bits] = 3u;
    const auto matches = [&] {
      words[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(words);
      std::vector<float> state(v2::state_float_count);
      std::memcpy(state.data(), words.data(), sizeof(words));
      return dump_detail::parallax_v2_state_matches_frame(state, stats, frame);
    };
    // An empty controller is an authenticated flat diagnostic before its first valid clock.
    ASSERT_TRUE(matches());
    words[v2::gain_last_observation_low] = 1000001u;
    words[v2::gain_clock_armed] = 1u;
    words[v2::gain_seed_count] = 1u;
    words[v2::gain_target_zero] = std::bit_cast<std::uint32_t>(2.0f);
    words[v2::gain_target_inverse_scale] = std::bit_cast<std::uint32_t>(0.25f);
    words[v2::gain_target_nearest] = std::bit_cast<std::uint32_t>(4.0f);
    words[v2::gain_display_limit] = std::bit_cast<std::uint32_t>(v2::direct_container_limit);
    words[v2::gain_seed_first_low] = words[v2::gain_seed_last_low] = 1000001u;
    words[v2::gain_seed_mean_nearest] = std::bit_cast<std::uint32_t>(4.0f);
    words[v2::gain_seed_mean_zero] = std::bit_cast<std::uint32_t>(2.0f);
    words[v2::center] = std::bit_cast<std::uint32_t>(2.0f);
    words[v2::inverse_scale] = std::bit_cast<std::uint32_t>(0.25f);
    words[v2::calibration_revision] = 1u;
    words[v2::frame_valid] = std::bit_cast<std::uint32_t>(1.0f);
    words[v2::renderer_authorization_bits] = v2::contract_tag;
    ASSERT_TRUE(matches());
    words[v2::frame_valid] = 0u;
    words[v2::renderer_authorization_bits] = 0u;
    words[v2::gain_clock_armed] = 0u;
    words[v2::gain_target_zero] = words[v2::gain_target_inverse_scale] = words[v2::gain_target_nearest] = 0u;
    ASSERT_TRUE(matches());
    for (const auto mode : {0u, 1u, 2u}) {
      frame.parallax_v2_joint_plane_mode = mode;
      EXPECT_FALSE(matches());
    }
    frame.parallax_v2_joint_plane_mode = 3u;
    frame.parallax_v2_requested_pop_strength = 1.0f;
    // A different valid requested gain remains independent of the retained scale and guard.
    frame.parallax_v2_requested_gain = v2::requested_gain_for_config(1.0f);
    EXPECT_TRUE(matches());
  }

  TEST(SbsDebugDumpAsyncTest, NativeAdaptiveSerializationRequiresQuantilesForValidOutput) {
    auto frame = gpu_trace_frame();
    frame.parallax_v2_joint_plane_mode = 3u;
    frame.parallax_v2_raw_coordinate_scale = 2.25f;
    frame.parallax_v2_requested_pop_strength = 1.0f;
    frame.parallax_v2_requested_gain = v2::requested_gain_for_config(1.0f);
    v2::state_words_t words {};
    words[v2::center] = std::bit_cast<std::uint32_t>(-2.0f);
    words[v2::inverse_scale] = std::bit_cast<std::uint32_t>(0.25f);
    words[v2::container_scale] = std::bit_cast<std::uint32_t>(1.0f);
    words[v2::calibration_revision] = 1u;
    words[v2::frame_valid] = std::bit_cast<std::uint32_t>(1.0f);
    words[v2::contract_tag_bits] = words[v2::renderer_authorization_bits] = v2::contract_tag;
    words[v2::joint_plane_mode_bits] = 3u;
    words[v2::gain_last_observation_low] = words[v2::gain_seed_first_low] = words[v2::gain_seed_last_low] = 1000001u;
    words[v2::gain_clock_armed] = words[v2::gain_seed_count] = 1u;
    words[v2::gain_target_zero] = words[v2::gain_seed_mean_zero] = words[v2::center];
    words[v2::gain_target_inverse_scale] = words[v2::inverse_scale];
    words[v2::gain_target_nearest] = words[v2::gain_seed_mean_nearest] = std::bit_cast<std::uint32_t>(4.0f);
    words[v2::gain_display_limit] = std::bit_cast<std::uint32_t>(v2::direct_container_limit);
    words[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(words);
    std::vector<float> state(v2::state_float_count);
    std::memcpy(state.data(), words.data(), sizeof(words));
    // Signed raw depth is valid Host evidence; no positive Game3D nearest-depth assumption.
    std::vector<float> stats {-2.0f, 0.5f, -5.0f, 0.0f, 16.0f, 16.0f, 1.0f, 0.0f};
    stats.resize(v2::frame_stats_float_count, 0.0f);
    stats[v2::frame_stat_percentile_low] = -4.0f;
    stats[v2::frame_stat_percentile_high] = 0.0f;
    stats[v2::frame_stat_percentile_valid] = 1.0f;
    stats[v2::frame_stat_percentile_bin_width] = 5.0f / 256.0f;
    ASSERT_TRUE(dump_detail::parallax_v2_state_matches_frame(state, stats, frame));
    stats[v2::frame_stat_percentile_valid] = 0.0f;
    EXPECT_FALSE(dump_detail::parallax_v2_state_matches_frame(state, stats, frame));
    stats[v2::frame_stat_percentile_valid] = 1.0f;
    stats[v2::frame_stat_percentile_high] = 1.0f;
    EXPECT_FALSE(dump_detail::parallax_v2_state_matches_frame(state, stats, frame));
    stats[v2::frame_stat_percentile_high] = 0.0f;
    stats[v2::frame_stat_population_std] = 0.0f;
    EXPECT_FALSE(dump_detail::parallax_v2_state_matches_frame(state, stats, frame));
  }

  TEST(SbsDebugDumpAsyncTest, NativeFlatSerializationRejectsMalformedQuantileTails) {
    auto frame = gpu_trace_frame();
    frame.parallax_v2_raw_coordinate_scale = 2.25f;
    frame.parallax_v2_requested_pop_strength = 1.0f;
    frame.parallax_v2_requested_gain = v2::requested_gain_for_config(1.0f);
    for (const auto mode : {v2::adaptive_policy_id}) {
      SCOPED_TRACE(mode);
      frame.parallax_v2_joint_plane_mode = mode;
      v2::state_words_t words {};
      words[v2::container_scale] = std::bit_cast<std::uint32_t>(1.0f);
      words[v2::contract_tag_bits] = v2::contract_tag;
      words[v2::joint_plane_mode_bits] = mode;
      words[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(words);
      std::vector<float> state(v2::state_float_count);
      std::memcpy(state.data(), words.data(), sizeof(words));
      std::vector<float> unavailable(v2::frame_stats_float_count, 0.0f);
      unavailable[v2::frame_stat_valid_count] = unavailable[v2::frame_stat_texel_count] = 16.0f;
      const auto matches = [&](const std::vector<float> &stats) {
        return dump_detail::parallax_v2_state_matches_frame(state, stats, frame);
      };
      ASSERT_TRUE(matches(unavailable));
      for (const auto invalid_flag : {-1.0f, 0.5f, 2.0f}) {
        auto corrupt = unavailable;
        corrupt[v2::frame_stat_percentile_valid] = invalid_flag;
        EXPECT_FALSE(matches(corrupt));
      }
      for (const auto field : {v2::frame_stat_percentile_low, v2::frame_stat_percentile_high,
             v2::frame_stat_percentile_bin_width}) {
        auto corrupt = unavailable;
        corrupt[field] = 0.001f;
        EXPECT_FALSE(matches(corrupt));
      }
      auto declared = unavailable;
      declared[v2::frame_stat_percentile_valid] = 1.0f;
      EXPECT_FALSE(matches(declared)); // Quantiles cannot authorize invalid moments.

      // Collapsed current statistics keep output flat, but their independent tail must still
      // obey the same flag, range and width contract as the Python diagnostic reader.
      declared[v2::frame_stat_valid] = 1.0f;
      declared[v2::frame_stat_minimum] = -1.0f;
      declared[v2::frame_stat_maximum] = 1.0f;
      declared[v2::frame_stat_percentile_low] = -0.5f;
      declared[v2::frame_stat_percentile_high] = 0.5f;
      declared[v2::frame_stat_percentile_bin_width] = 2.0f / 256.0f;
      ASSERT_TRUE(matches(declared));
      for (const auto field : {v2::frame_stat_percentile_low, v2::frame_stat_percentile_high,
             v2::frame_stat_percentile_bin_width}) {
        auto corrupt = declared;
        corrupt[field] = field == v2::frame_stat_percentile_high ? 2.0f : -2.0f;
        EXPECT_FALSE(matches(corrupt));
      }
      auto reversed = declared;
      reversed[v2::frame_stat_percentile_low] = 0.75f;
      EXPECT_FALSE(matches(reversed));
    }
  }

  TEST(SbsDebugDumpAsyncTest, NativeSubtitleValidationAcceptsOnlyNonnegativeUiPlaneWithinContainer) {
    constexpr models::depth_tensor_content_rect_t content {0u, 0u, 770u, 434u};
    const auto frame = subtitle_frame(content, 3440u, 1440u);
    ASSERT_TRUE(models::subtitle_analysis_field_valid(
      frame.depth_input_region.width(), frame.depth_input_region.height(),
      {frame.model_width, frame.model_height}, content
    ));
    auto plane_state = current_subtitle_plane(frame, false, false);

    const float local_plane = 4.0f / 3440.0f;
    for (const float candidate : {
           0.0f,
           local_plane,
           v2::direct_container_limit,
         }) {
      plane_state[v2::subtitle_plane_adaptive_offset + 3u] = std::bit_cast<std::uint32_t>(candidate);
      EXPECT_TRUE(plane_state_matches_frame(plane_state, frame));
    }
    for (const float candidate : {
           -local_plane,
           -v2::direct_container_limit,
           std::nextafter(
             -v2::direct_container_limit,
             -std::numeric_limits<float>::infinity()
           ),
           std::nextafter(
             v2::direct_container_limit,
             std::numeric_limits<float>::infinity()
           ),
           std::numeric_limits<float>::quiet_NaN(),
         }) {
      plane_state[v2::subtitle_plane_adaptive_offset + 3u] = std::bit_cast<std::uint32_t>(candidate);
      EXPECT_FALSE(plane_state_matches_frame(plane_state, frame));
    }
  }

}  // namespace
