// SPDX-License-Identifier: GPL-3.0-only
// Exercise the actual publisher state transitions without loading an add-on into a game.
#include "exporter_internal.h"
extern "C" {
  BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID);
  __declspec(dllexport) void AddonUninit(HMODULE addon, HMODULE reshade);
  // ReShade's header-only logging API locates these exports; no ReShade is loaded here.
  __declspec(dllexport) bool ReShadeRegisterAddon(void *, std::uint32_t) { return false; }
  __declspec(dllexport) const char *ReShadeVersion = "6.9.1";
  __declspec(dllexport) void ReShadeUnregisterAddon(void *) {}
  __declspec(dllexport) void ReShadeLogMessage(void *, int, const char *message) { std::puts(message); }
}
#include "depth_hold.h"
#include "streamline_depth_provider.h"
#include "game3d_frame_record.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <future>
#include <limits>
#include <stdexcept>
#include <thread>
#include "test_exporter_async_d3d12.h"

namespace sunshine_streamline::provider {
  void test_describe_copied_depth(sunshine_depth::frame_depth &, const depth_capture::packet &,
    const sunshine_depth::frame_depth &, reshade::api::resource, reshade::api::resource_view, std::uint64_t);
}

namespace sunshine_exporter {
  void require(bool result, const char *message) {
    if (!result) {
      throw std::runtime_error(message);
    }
  }

  namespace runtime_fixture {
    using namespace reshade::api;
    // A real interface implementation with no attached add-on state. Lifecycle
    // invalidation may query private data; every other unexpected call fails.
    struct empty_runtime : effect_runtime {
      void get_private_data(const uint8_t[16], uint64_t *data) const override { *data = 0; }
#define UNEXPECTED_RUNTIME_CALL(...) __VA_ARGS__ override { throw std::runtime_error("Unexpected ReShade runtime call: " #__VA_ARGS__); }
      UNEXPECTED_RUNTIME_CALL(uint64_t get_native() const)
      UNEXPECTED_RUNTIME_CALL(void set_private_data(const uint8_t[16], uint64_t))
      UNEXPECTED_RUNTIME_CALL(device *get_device())
      UNEXPECTED_RUNTIME_CALL(void *get_hwnd() const)
      UNEXPECTED_RUNTIME_CALL(resource get_back_buffer(uint32_t index))
      UNEXPECTED_RUNTIME_CALL(uint32_t get_back_buffer_count() const)
      UNEXPECTED_RUNTIME_CALL(uint32_t get_current_back_buffer_index() const)
      UNEXPECTED_RUNTIME_CALL(command_queue *get_command_queue())
      UNEXPECTED_RUNTIME_CALL(void render_effects(command_list *cmd_list, resource_view rtv, resource_view rtv_srgb))
      UNEXPECTED_RUNTIME_CALL(bool capture_screenshot(void *pixels))
      UNEXPECTED_RUNTIME_CALL(void get_screenshot_width_and_height(uint32_t *out_width, uint32_t *out_height) const)
      UNEXPECTED_RUNTIME_CALL(bool is_key_down(uint32_t keycode) const)
      UNEXPECTED_RUNTIME_CALL(bool is_key_pressed(uint32_t keycode) const)
      UNEXPECTED_RUNTIME_CALL(bool is_key_released(uint32_t keycode) const)
      UNEXPECTED_RUNTIME_CALL(bool is_mouse_button_down(uint32_t button) const)
      UNEXPECTED_RUNTIME_CALL(bool is_mouse_button_pressed(uint32_t button) const)
      UNEXPECTED_RUNTIME_CALL(bool is_mouse_button_released(uint32_t button) const)
      UNEXPECTED_RUNTIME_CALL(void get_mouse_cursor_position(uint32_t *out_x, uint32_t *out_y, int16_t *out_wheel_delta = nullptr) const)
      UNEXPECTED_RUNTIME_CALL(void enumerate_uniform_variables(const char *effect_name, void(*callback)(effect_runtime *runtime, effect_uniform_variable variable, void *user_data), void *user_data))
      UNEXPECTED_RUNTIME_CALL(effect_uniform_variable find_uniform_variable(const char *effect_name, const char *variable_name) const)
      UNEXPECTED_RUNTIME_CALL(void get_uniform_variable_type(effect_uniform_variable variable, format *out_base_type, uint32_t *out_rows = nullptr, uint32_t *out_columns = nullptr, uint32_t *out_array_length = nullptr) const)
      UNEXPECTED_RUNTIME_CALL(void get_uniform_variable_name(effect_uniform_variable variable, char *name, size_t *name_size) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_bool_from_uniform_variable(effect_uniform_variable variable, const char *name, bool *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_float_from_uniform_variable(effect_uniform_variable variable, const char *name, float *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_int_from_uniform_variable(effect_uniform_variable variable, const char *name, int32_t *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_uint_from_uniform_variable(effect_uniform_variable variable, const char *name, uint32_t *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_string_from_uniform_variable(effect_uniform_variable variable, const char *name, char *value, size_t *value_size) const)
      UNEXPECTED_RUNTIME_CALL(void get_uniform_value_bool(effect_uniform_variable variable, bool *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(void get_uniform_value_float(effect_uniform_variable variable, float *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(void get_uniform_value_int(effect_uniform_variable variable, int32_t *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(void get_uniform_value_uint(effect_uniform_variable variable, uint32_t *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(void set_uniform_value_bool(effect_uniform_variable variable, const bool *values, size_t count, size_t array_index = 0))
      UNEXPECTED_RUNTIME_CALL(void set_uniform_value_float(effect_uniform_variable variable, const float *values, size_t count, size_t array_index = 0))
      UNEXPECTED_RUNTIME_CALL(void set_uniform_value_int(effect_uniform_variable variable, const int32_t *values, size_t count, size_t array_index = 0))
      UNEXPECTED_RUNTIME_CALL(void set_uniform_value_uint(effect_uniform_variable variable, const uint32_t *values, size_t count, size_t array_index = 0))
      UNEXPECTED_RUNTIME_CALL(void enumerate_texture_variables(const char *effect_name, void(*callback)(effect_runtime *runtime, effect_texture_variable variable, void *user_data), void *user_data))
      UNEXPECTED_RUNTIME_CALL(effect_texture_variable find_texture_variable(const char *effect_name, const char *variable_name) const)
      UNEXPECTED_RUNTIME_CALL(void get_texture_variable_name(effect_texture_variable variable, char *name, size_t *name_size) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_bool_from_texture_variable(effect_texture_variable variable, const char *name, bool *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_float_from_texture_variable(effect_texture_variable variable, const char *name, float *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_int_from_texture_variable(effect_texture_variable variable, const char *name, int32_t *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_uint_from_texture_variable(effect_texture_variable variable, const char *name, uint32_t *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_string_from_texture_variable(effect_texture_variable variable, const char *name, char *value, size_t *value_size) const)
      UNEXPECTED_RUNTIME_CALL(void update_texture(effect_texture_variable variable, const uint32_t width, const uint32_t height, const void *pixels))
      UNEXPECTED_RUNTIME_CALL(void get_texture_binding(effect_texture_variable variable, resource_view *out_srv, resource_view *out_srv_srgb) const)
      UNEXPECTED_RUNTIME_CALL(void update_texture_bindings(const char *semantic, resource_view srv, resource_view srv_srgb))
      UNEXPECTED_RUNTIME_CALL(void enumerate_techniques(const char *effect_name, void(*callback)(effect_runtime *runtime, effect_technique technique, void *user_data), void *user_data))
      UNEXPECTED_RUNTIME_CALL(effect_technique find_technique(const char *effect_name, const char *technique_name))
      UNEXPECTED_RUNTIME_CALL(void get_technique_name(effect_technique technique, char *name, size_t *name_size) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_bool_from_technique(effect_technique technique, const char *name, bool *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_float_from_technique(effect_technique technique, const char *name, float *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_int_from_technique(effect_technique technique, const char *name, int32_t *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_uint_from_technique(effect_technique technique, const char *name, uint32_t *values, size_t count, size_t array_index = 0) const)
      UNEXPECTED_RUNTIME_CALL(bool get_annotation_string_from_technique(effect_technique technique, const char *name, char *value, size_t *value_size) const)
      UNEXPECTED_RUNTIME_CALL(bool get_technique_state(effect_technique technique) const)
      UNEXPECTED_RUNTIME_CALL(void set_technique_state(effect_technique technique, bool enabled))
      UNEXPECTED_RUNTIME_CALL(bool get_preprocessor_definition(const char *name, char *value, size_t *value_size) const)
      UNEXPECTED_RUNTIME_CALL(void set_preprocessor_definition(const char *name, const char *value))
      UNEXPECTED_RUNTIME_CALL(void render_technique(effect_technique technique, command_list *cmd_list, resource_view rtv, resource_view rtv_srgb = { 0 }))
      UNEXPECTED_RUNTIME_CALL(bool get_effects_state() const)
      UNEXPECTED_RUNTIME_CALL(void set_effects_state(bool enabled))
      UNEXPECTED_RUNTIME_CALL(void get_current_preset_path(char *path, size_t *path_size) const)
      UNEXPECTED_RUNTIME_CALL(void set_current_preset_path(const char *path))
      UNEXPECTED_RUNTIME_CALL(void reorder_techniques(size_t count, const effect_technique *techniques))
      UNEXPECTED_RUNTIME_CALL(void block_input_next_frame())
      UNEXPECTED_RUNTIME_CALL(uint32_t last_key_pressed() const)
      UNEXPECTED_RUNTIME_CALL(uint32_t last_key_released() const)
      UNEXPECTED_RUNTIME_CALL(void get_uniform_variable_effect_name(effect_uniform_variable variable, char *effect_name, size_t *effect_name_size) const)
      UNEXPECTED_RUNTIME_CALL(void get_texture_variable_effect_name(effect_texture_variable variable, char *effect_name, size_t *effect_name_size) const)
      UNEXPECTED_RUNTIME_CALL(void get_technique_effect_name(effect_technique technique, char *effect_name, size_t *effect_name_size) const)
      UNEXPECTED_RUNTIME_CALL(void save_current_preset() const)
      UNEXPECTED_RUNTIME_CALL(bool get_preprocessor_definition_for_effect(const char *effect_name, const char *name, char *value, size_t *value_size) const)
      UNEXPECTED_RUNTIME_CALL(void set_preprocessor_definition_for_effect(const char *effect_name, const char *name, const char *value))
      UNEXPECTED_RUNTIME_CALL(bool open_overlay(bool open, input_source source))
      UNEXPECTED_RUNTIME_CALL(void set_color_space(color_space color_space))
      UNEXPECTED_RUNTIME_CALL(void reset_uniform_value(effect_uniform_variable variable))
      UNEXPECTED_RUNTIME_CALL(void reload_effect_next_frame(const char *effect_name))
      UNEXPECTED_RUNTIME_CALL(void export_current_preset(const char *path) const)
      UNEXPECTED_RUNTIME_CALL(void save_screenshot(const char *postfix = nullptr))
#undef UNEXPECTED_RUNTIME_CALL
    };
  }

  struct publisher_tests {
    static void adaptive_ui_source_provenance() {
      sunshine_depth::frame_depth depth;
      depth.ready = true; depth.runtime_epoch = 3;
      depth.source_id = 100; depth.layout_epoch = 7; depth.frame_index = 50;
      scene_parameters_t scene;
      scene.ready = true; scene.generic_routing_epoch = 12;
      const auto a = resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), {}, scene, 17, 1000);
      require(a.eligible && a.epoch == 3 && a.source_id == 100 && a.revision == 7 &&
          a.sequence == 50 && a.tick_ms == 1000 && a.generic_basis_epoch == 17 && a.generic_routing_epoch == 12,
        "Generic UI observation lost capture provenance or logical placement scope");
      depth.source_id = 200; depth.layout_epoch = 11; depth.frame_index = 51;
      const auto b = resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), a, scene, 17, 1016);
      require(b.eligible && b.source_id != a.source_id && b.revision != a.revision && b.sequence == 51 &&
          b.tick_ms == 1016 && b.epoch == a.epoch && b.generic_basis_epoch == a.generic_basis_epoch &&
          b.generic_routing_epoch == a.generic_routing_epoch && sunshine_game3d::ui_adaptive::same_scope(a, b),
        "Physical buffer rotation changed the logical UI scope or erased member provenance");
      const auto repeated = resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), b, scene, 17, 1050);
      require(repeated.tick_ms == b.tick_ms && repeated.sequence == b.sequence,
        "Repeated access made the same generic depth capture fresh again");
      scene.generic_routing_epoch = 13;
      const auto rerouted = resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), b, scene, 17, 1066);
      require(rerouted.generic_routing_epoch == 13 && !sunshine_game3d::ui_adaptive::same_scope(b, rerouted),
        "A new preferred capture group retained the old UI routing identity");
      require(!resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), b, scene, 0, 1066).eligible,
        "Generic UI observation without a basis fell back to provider matching");
      scene.generic_routing_epoch = 0;
      require(!resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), b, scene, 17, 1066).eligible,
        "Generic UI observation without authoritative routing was admitted");
      scene.generic_routing_epoch = 12; scene.ready = false;
      require(!resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), b, scene, 17, 1066).eligible,
        "Uncalibrated generic depth became adaptive UI evidence");
      scene.ready = true;
      depth.provided.epoch = 9; depth.provided.observation_revision = 4;
      depth.provided.source_id = 1000; depth.provided.viewport = 2;
      depth.provided.sequence = 55; depth.provided.tick = 990;
      const auto provided = resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), b, scene, 17, 1066);
      require(provided.eligible && provided.epoch == 9 && provided.revision == 4 && provided.source_id == 1000 &&
          provided.viewport == 2 && provided.sequence == 55 && provided.tick_ms == 990 &&
          provided.generic_basis_epoch == 0 && provided.generic_routing_epoch == 0,
        "Provider logical identity was replaced by generic resource or roster metadata");
      depth.reused_depth = true;
      const auto held = resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), provided, scene, 19, 1100);
      require(held.eligible && held.epoch == provided.epoch && held.revision == provided.revision &&
          held.source_id == provided.source_id && held.sequence == provided.sequence && held.tick_ms == provided.tick_ms &&
          held.generic_basis_epoch == 0 && held.generic_routing_epoch == 0,
        "FG reuse fabricated new UI evidence or acquired a generic placement scope");
      depth.ready = false;
      require(!resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), held, scene, 19, 1116).eligible,
        "Unavailable depth remained eligible for adaptive UI observation");
    }

    static void retained_depth_decision() {
      using namespace sunshine_streamline;
      using action = sunshine_game3d::depth_output::display_action;
      using sunshine_scene_depth::provider_kind;
      sunshine_game3d::depth_output::retained_depth previous;
      previous.capture_id = 500; previous.real_present = 100;
      previous.width = 1920; previous.height = 1080; previous.format = 39; previous.view_format = 41;
      previous.area = {0, 0, 1920, 1080};
      auto &metadata = previous.metadata;
      metadata.provider = provider_kind::streamline;
      metadata.epoch = 8; metadata.viewport = 2; metadata.sequence = 30; metadata.tick = 1000;
      metadata.observation_revision = 4; metadata.feedback.revision = 5;
      // The next ordinary SR evaluation is still in flight in a pipelined game.
      depth_capture::acquisition_decision pending;
      pending.source_valid = pending.pending_frame = true;
      pending.provider = metadata.provider; pending.epoch = metadata.epoch;
      pending.source_id = metadata.source_id; pending.viewport = metadata.viewport;
      pending.sequence = 31; pending.capture_id = 501;
      const auto decide = [&](const sunshine_game3d::depth_output::retained_depth &before, const depth_capture::acquisition_decision &proof,
          const depth_capture::packet &candidate = {}, depth_capture::selection_policy policy = {}, std::uint64_t now = 1032) {
        return sunshine_game3d::depth_output::decide_display(proof, candidate, before, policy, now);
      };
      const auto held = [&](const sunshine_game3d::depth_output::retained_depth &before, const depth_capture::acquisition_decision &proof,
          const depth_capture::packet &candidate = {}, depth_capture::selection_policy policy = {}, std::uint64_t now = 1032) {
        const auto result = decide(before, proof, candidate, policy, now);
        return result.action == action::hold && std::strcmp(result.reason, "retained_copy") == 0;
      };
      require(held(previous, pending), "A pending SR frame discarded the newest finished depth");
      // Finished pixels outlive newer failures, gaps and metadata bookkeeping.
      auto failed = pending; failed.source_valid = failed.pending_frame = false;
      require(held(previous, failed) && held(previous, {}), "A failed or missing newer evaluation discarded finished depth");
      auto repeated = pending;
      repeated.sequence = metadata.sequence; repeated.capture_id = previous.capture_id;
      repeated.pending_frame = false; repeated.repeated_frame = true;
      require(held(previous, repeated), "A repeated frame discarded its own copy");
      auto reset = previous;
      reset.metadata.feedback.reset = true; ++reset.metadata.feedback.revision; ++reset.metadata.observation_revision;
      require(held(reset, pending), "A camera reset or observation bookkeeping discarded finished depth");
      auto ngx = previous; ngx.metadata.provider = provider_kind::ngx; ngx.metadata.source_id = 7;
      auto ngx_pending = pending; ngx_pending.provider = provider_kind::ngx; ngx_pending.source_id = 7;
      require(held(ngx, ngx_pending, {}, {}, 1100), "NGX was limited to a special one-present hold");
      auto fg = previous;
      fg.metadata.frame_generation_input = true; fg.metadata.source_id = (1ull << 63) | 2;
      auto fg_pending = pending; fg_pending.source_id = fg.metadata.source_id;
      const depth_capture::selection_policy fg_policy{true, metadata.epoch, metadata.viewport};
      require(held(fg, fg_pending, {}, fg_policy), "FG pending frame discarded its finished input depth");
      // A present with no FG nomination (for example an unusable tag lifetime) gets the FG
      // scope without a sequence from classify_acquisition. It contradicts nothing: hold.
      depth_capture::acquisition_decision fg_gap;
      fg_gap.epoch = fg_policy.epoch; fg_gap.viewport = fg_policy.viewport; fg_gap.source_id = fg.metadata.source_id;
      require(held(fg, fg_gap, {}, fg_policy), "A present without an FG nomination discarded finished FG input depth");
      auto other_scope = fg_gap; ++other_scope.source_id;
      require(!held(fg, other_scope, {}, fg_policy), "A different FG source without a sequence held old depth");
      // The viewport's ordinary copy of the scope's epoch is its FG input's
      // predecessor (one display lineage): required FG holds it while that
      // input is pending, and refuses another viewport's or epoch's.
      const auto lineage = decide(previous, fg_pending, {}, fg_policy);
      require(lineage.action == action::hold && std::strcmp(lineage.reason, "FG_copy_pending") == 0,
        "Required FG dropped its viewport's ordinary copy while its own input was pending");
      for (unsigned mismatch = 0; mismatch != 2; ++mismatch) {
        auto other = previous;
        if (mismatch == 0) ++other.metadata.epoch; else ++other.metadata.viewport;
        require(!held(other, fg_pending, {}, fg_policy) &&
            std::strcmp(decide(other, fg_pending, {}, fg_policy).reason, "FG_scope_changed") == 0,
          "Ordinary depth of another scope stood in for required FG input");
      }
      for (unsigned mismatch = 0; mismatch != 2; ++mismatch) {
        auto policy = fg_policy;
        if (mismatch == 0) ++policy.epoch; else ++policy.viewport;
        require(!held(fg, fg_pending, {}, policy), "A different FG scope held old depth");
      }

      require(decide({}, pending).action == action::invalidate &&
          std::strcmp(decide({}, pending).reason, "no_retained_depth") == 0,
        "An empty cache was revived without fresh pixels");
      for (unsigned field = 0; field != 6; ++field) {
        auto before = previous;
        auto current = pending;
        switch (field) {
          case 0: current.provider = provider_kind::ngx; break;
          case 1: ++current.epoch; break;
          case 2: ++current.source_id; break;
          case 3: ++current.viewport; break;
          case 4: current.sequence = metadata.sequence - 1; break;
          case 5: before.metadata.epoch = 0; break;
        }
        require(decide(before, current).action == action::invalidate, "A changed or unknown source inherited retained depth");
      }
      for (const auto now : {999ull, 1250ull}) {
        const auto expired = decide(previous, pending, {}, {}, now);
        require(expired.action == action::invalidate && std::strcmp(expired.reason, "retained_depth_expired") == 0,
          "Hold extended the original capture's age or accepted a backwards clock");
      }
      require(held(previous, pending, {}, {}, 1249), "Hold ended before the source age bound");

      depth_capture::packet candidate;
      static_cast<sunshine_scene_depth::frame &>(candidate.metadata) = metadata;
      candidate.metadata.sequence = pending.sequence;
      candidate.width = previous.width; candidate.height = previous.height; candidate.format = previous.format;
      candidate.srv_format = previous.view_format;
      candidate.area = previous.area; candidate.capture_id = pending.capture_id;
      auto selected = pending; selected.source_selected = true;
      require(held(previous, selected, candidate), "A selected unready snapshot could not retain finished private pixels");
      auto changed_encoding = candidate;
      changed_encoding.metadata.projection.encoding = sunshine_scene_depth::depth_encoding::linear_distance;
      require(std::strcmp(decide(previous, selected, changed_encoding).reason, "depth_encoding_changed") == 0,
        "Retained pixels crossed a changed depth encoding");
      // A new render size of the same source (dynamic resolution: a new
      // allocation, or a new extent within one) is no change: the held copy
      // keeps its own size and rectangle. Assassin's Creed Shadows with FG on
      // (10-23) changed its SR depth allocation every few frames, and each
      // change dropped depth for 125-438 ms as depth_shape_changed.
      for (unsigned field = 0; field != 8; ++field) {
        auto next = candidate;
        switch (field) {
          case 0: next.width += 236; break;
          case 1: next.height += 134; break;
          case 2: next.area.left += 8; next.area.width -= 8; break;
          case 3: next.area.top += 4; next.area.height -= 4; break;
          case 4: next.area.width -= 128; break;
          case 5: next.area.height -= 72; break;
          case 6: next.width = 2442; next.height = 1374; next.area = {0, 0, 2442, 1374}; break;
          case 7: next.width = 2206; next.height = 1240; next.area = {0, 0, 2048, 1152}; break;
        }
        require(held(previous, selected, next), "A new render size of the same source discarded its finished copy");
      }
      // Another storage family, another view of it or another resource kind is
      // another encoding: the old copy cannot stand in until a fresh copy.
      for (unsigned field = 0; field != 3; ++field) {
        auto next = candidate;
        switch (field) {
          case 0: ++next.format; break;
          case 1: ++next.srv_format; break;
          case 2: next.metadata.resource.kind = sunshine_scene_depth::resource_kind::display_depth; break;
        }
        const auto rejected = decide(previous, selected, next);
        require(rejected.action == action::invalidate && std::strcmp(rejected.reason, "depth_format_changed") == 0,
          "A changed depth storage format, view or kind inherited old private pixels");
      }
      candidate.pixel_ready = true;
      require(decide({}, selected, candidate).action == action::copy_fresh &&
          decide(previous, selected, candidate).action == action::copy_fresh,
        "Fresh pixels did not take precedence over a held or absent copy");
      candidate.metadata.feedback.reset = true; ++candidate.metadata.observation_revision;
      require(decide(previous, selected, candidate).action == action::copy_fresh,
        "A valid reset frame or later observation could not establish a fresh private copy");
      candidate.pixel_ready = false;
      require(decide({}, selected, candidate).action == action::invalidate,
        "A selected source without ready pixels authorized a fresh copy");

      presentation_scope::fg_view source_policy;
      frame_generation_snapshot fg_snapshot;
      fg_snapshot.known = fg_snapshot.enabled = true; fg_snapshot.epoch = metadata.epoch;
      fg_snapshot.viewport = metadata.viewport; fg_snapshot.generated_frames = 1;
      source_policy.update(frame_generation_query_status::observed, fg_snapshot);
      const auto excluded = source_policy.update(frame_generation_query_status::ambiguous, {});
      require(!excluded.require_frame_generation && excluded.exclude_unconfirmed_fg && !excluded.epoch,
        "Ambiguous FG kept a mandatory missing scope or failed to revoke FG input authority");
      require(!held(fg, fg_pending, {}, excluded), "Ambiguous FG inherited a previous FG display copy");
      auto fg_candidate = candidate;
      fg_candidate.pixel_ready = true;
      fg_candidate.metadata.frame_generation_input = true; fg_candidate.metadata.source_id = fg.metadata.source_id;
      auto fg_selected = fg_pending; fg_selected.source_selected = true;
      require(decide(fg, fg_selected, fg_candidate, excluded).action == action::invalidate &&
          decide({}, fg_selected, fg_candidate, excluded).action == action::invalidate,
        "Ready old-scope FG pixels bypassed explicit FG exclusion");

      depth_capture::packet fallback;
      fallback.capture_id = 900; fallback.pixel_ready = true;
      fallback.width = 1280; fallback.height = 720; fallback.format = 41; fallback.area = {0, 0, 1280, 720};
      fallback.metadata.provider = provider_kind::ngx;
      fallback.metadata.epoch = 17; fallback.metadata.source_id = 99;
      fallback.metadata.sequence = 70; fallback.metadata.tick = 1032;
      fallback.metadata.projection.encoding = sunshine_scene_depth::depth_encoding::linear_distance;
      fallback.metadata.projection.direction_supplied = true;
      depth_capture::acquisition_decision fresh;
      fresh.source_selected = fresh.source_valid = true; fresh.capture_id = fallback.capture_id;
      fresh.provider = fallback.metadata.provider; fresh.epoch = fallback.metadata.epoch;
      fresh.source_id = fallback.metadata.source_id; fresh.sequence = fallback.metadata.sequence;
      fresh.viewport = fallback.metadata.viewport;
      require(decide(fg, fresh, fallback, excluded).action == action::copy_fresh &&
          decide({}, fresh, fallback, excluded).action == action::copy_fresh,
        "Revoked SL FG scope blocked an independently valid fresh NGX linear-depth copy");
      const auto later_fallback = source_policy.update(frame_generation_query_status::unavailable, {});
      require(decide(fg, fresh, fallback, later_fallback).action == action::copy_fresh,
        "An unavailable query disabled independently valid fallback after FG revocation");
      fallback.pixel_ready = false;
      require(decide(fg, fresh, fallback, excluded).action == action::invalidate &&
          decide(previous, fresh, fallback).action == action::invalidate,
        "Pending NGX fallback inherited another source's pixels or encoding");
    }

    // The frame record (game3d_frame_record.h) names each depth decision of
    // these timelines as provider::begin and Generic hand it over. The
    // provider's row comes from its own mapping (provider::describe_acquisition
    // and describe_display) of what the fixture states the runtime did: the
    // acquisition as the capture owner reports it (the copied frame when it
    // selected one), the scope's selection for a live or silent FG scope (a
    // silent one as select_frame_generation_scope returns it but for its
    // tie_epoch and tie_viewport, which only select_latest_capture reads:
    // describe_acquisition reads the scope's silent and
    // exclude_unconfirmed_fg; the seam characterization pins the scope
    // selection), association, handoff, and a display whose fresh
    // copy or hold of held succeeds. It decides nothing (P0b).
    static sunshine_game3d::api_depth_decision provider_decision(
        const sunshine_streamline::depth_capture::acquisition_decision &proof,
        const sunshine_streamline::depth_capture::selection_policy &policy, bool fg_silent, bool associated, bool handoff,
        const sunshine_game3d::depth_output::display_decision &shown, bool frame_generation_input,
        sunshine_streamline::depth_capture::selection_reason selection,
        sunshine_streamline::depth_capture::status result = sunshine_streamline::depth_capture::status::ready,
        const sunshine_scene_depth::frame &held = {}) {
      namespace depth_capture = sunshine_streamline::depth_capture;
      namespace provider = sunshine_streamline::provider;
      depth_capture::capture_diagnostic capture;
      capture.capture_id = proof.capture_id; capture.sequence = proof.sequence; capture.epoch = proof.epoch;
      capture.provider = proof.provider; capture.viewport = proof.viewport; capture.source_id = proof.source_id;
      capture.frame_generation_input = frame_generation_input;
      capture.selection = selection; capture.result = result;
      sunshine_scene_depth::frame copied;
      copied.provider = proof.provider; copied.epoch = proof.epoch; copied.viewport = proof.viewport;
      copied.source_id = proof.source_id; copied.sequence = proof.sequence;
      copied.frame_generation_input = frame_generation_input;
      const provider::frame_generation_selection scope{fg_silent ? depth_capture::selection_policy{} : policy, fg_silent};
      auto out = provider::describe_acquisition(policy, scope, associated, handoff, capture,
        proof.source_selected ? &copied : nullptr);
      const bool fresh = shown.action == sunshine_game3d::depth_output::display_action::copy_fresh;
      provider::describe_display(out, fresh, fresh || shown.action == sunshine_game3d::depth_output::display_action::hold, shown.reason,
        held);
      return out;
    }
    static void frame_record_mirrors_depth_decisions() {
      using namespace sunshine_streamline;
      using sunshine_game3d::source_slot;
      using sunshine_game3d::source_state;
      using sunshine_scene_depth::provider_kind;
      using action = sunshine_game3d::depth_output::display_action;
      using reason = depth_capture::selection_reason;
      const auto row_is = [](const sunshine_game3d::source_status &row, source_state state, const char *reason,
          source_slot fallback = source_slot::none) {
        return row.state == state && std::strcmp(row.reason, reason) == 0 && row.fallback_to == fallback;
      };
      // Ordinary SR depth of one pipelined Streamline source (the timeline of
      // retained_depth_decision): fresh, held while its successor is pending,
      // expired to mono under association, released to Generic, a handoff.
      sunshine_game3d::depth_output::retained_depth previous;
      previous.capture_id = 500; previous.width = 1920; previous.height = 1080; previous.format = 39;
      previous.view_format = 41; previous.area = {0, 0, 1920, 1080};
      auto &metadata = previous.metadata;
      metadata.provider = provider_kind::streamline;
      metadata.epoch = 8; metadata.viewport = 2; metadata.sequence = 30; metadata.tick = 1000;
      depth_capture::packet candidate;
      static_cast<sunshine_scene_depth::frame &>(candidate.metadata) = metadata;
      candidate.metadata.sequence = 31; candidate.metadata.tick = 1030;
      candidate.width = previous.width; candidate.height = previous.height; candidate.format = previous.format;
      candidate.srv_format = previous.view_format; candidate.area = previous.area; candidate.capture_id = 501;
      candidate.pixel_ready = true;
      depth_capture::acquisition_decision selected;
      selected.source_selected = selected.source_valid = true;
      selected.provider = metadata.provider; selected.epoch = metadata.epoch; selected.viewport = metadata.viewport;
      selected.sequence = 31; selected.capture_id = 501;
      sunshine_game3d::frame_record record;
      const auto fresh = sunshine_game3d::depth_output::decide_display(selected, candidate, {}, {}, 1032);
      require(fresh.action == action::copy_fresh, "Frame record fixture lost its fresh copy");
      sunshine_game3d::record_api_depth(record, provider_decision(selected, {}, false, true, false, fresh, false,
        reason::current_capture, depth_capture::status::ready, candidate.metadata), 1, 1032);
      const auto &fg = record[source_slot::fg_depth];
      const auto &scene = record[source_slot::scene_depth];
      const auto &hold = record[source_slot::hold];
      require(record.present == 1 && record.depth_owner == source_slot::scene_depth &&
          row_is(scene, source_state::ready, "fresh_copy") && scene.first_ready_ms == 1032 && scene.epoch == 8 &&
          scene.key.api == sunshine_game3d::source_api::streamline && scene.key.viewport == 2 && !scene.key.id &&
          row_is(fg, source_state::inactive, "FG_off") && row_is(hold, source_state::inactive, "API_depth_ready") &&
          record.depth_tick_ms == candidate.metadata.tick,
        "The frame record did not name a fresh SR copy as scene depth, with its capture tick");
      sunshine_game3d::record_generic_depth(record, {true}, 1, 1032);
      require(row_is(record[source_slot::generic], source_state::inactive, "API_depth_owner") &&
          record.depth_owner == source_slot::scene_depth, "Generic's row took the Present from API depth");
      // The successor is pending: the display decision holds the finished copy.
      auto pending = selected;
      pending.source_selected = false; pending.pending_frame = true; pending.capture_id = 502; pending.sequence = 32;
      const auto held = sunshine_game3d::depth_output::decide_display(pending, {}, previous, {}, 1100);
      require(held.action == action::hold, "Frame record fixture lost its retained copy");
      sunshine_game3d::record_api_depth(record, provider_decision(pending, {}, false, true, false, held, false,
        reason::no_completed_snapshot, depth_capture::status::recorded, previous.metadata), 2, 1100);
      require(record.depth_owner == source_slot::scene_depth && row_is(scene, source_state::held, "retained_copy") &&
          scene.first_ready_ms == 1032 && row_is(hold, source_state::inactive, "API_depth_ready") &&
          record.depth_tick_ms == previous.metadata.tick,
        "The frame record did not name the held copy and its capture tick, or restarted its first ready time");
      // The held copy names its own source, not a pending capture of another
      // provider that the acquisition reported in front of it.
      auto other = pending; other.provider = provider_kind::ngx; other.source_id = 7; other.epoch = 9;
      const auto held_other = provider_decision(other, {}, false, true, false, held, false,
        reason::no_completed_snapshot, depth_capture::status::recorded, previous.metadata);
      require(held_other.reused && held_other.reported && held_other.source.api == sunshine_game3d::source_api::streamline &&
          held_other.source.viewport == 2 && !held_other.source.id && held_other.epoch == 8 &&
          std::strcmp(held_other.display_reason, "retained_copy") == 0,
        "A held copy named the other provider's pending capture");
      // The copy outlived the source age: mono under the queue's association.
      auto failed = pending; failed.pending_frame = false; failed.source_valid = false;
      const auto expired = sunshine_game3d::depth_output::decide_display(failed, {}, previous, {}, 1250);
      require(expired.action == action::invalidate, "Frame record fixture kept an expired copy");
      sunshine_game3d::record_api_depth(record, provider_decision(failed, {}, false, true, false, expired, false,
        reason::not_attempted, depth_capture::status::failed), 3, 1250);
      require(record.depth_owner == source_slot::hold &&
          row_is(scene, source_state::refused, "failed", source_slot::hold) && scene.first_ready_ms == 1032 &&
          row_is(hold, source_state::mono, "provider_associated") && !record.depth_tick_ms,
        "The frame record did not name API ownership held in mono");
      // The association expired: Generic decides.
      sunshine_game3d::record_api_depth(record, provider_decision(failed, {}, false, false, false, expired, false,
        reason::not_attempted, depth_capture::status::failed), 4, 1400);
      sunshine_game3d::record_generic_depth(record, {false, source_state::ready, "ready", 77}, 4, 1400);
      const auto &generic = record[source_slot::generic];
      require(record.depth_owner == source_slot::generic &&
          row_is(scene, source_state::refused, "failed", source_slot::generic) &&
          row_is(hold, source_state::absent, "source_not_associated", source_slot::generic) &&
          row_is(generic, source_state::ready, "ready") && generic.key.id == 77 && generic.first_ready_ms == 1400,
        "The frame record did not name the Generic fallback");
      // A provider handoff holds API ownership in mono instead.
      sunshine_game3d::record_api_depth(record, provider_decision({}, {}, false, false, true, {}, false,
        reason::no_current_nomination), 5, 1450);
      sunshine_game3d::record_generic_depth(record, {true}, 5, 1450);
      require(record.depth_owner == source_slot::hold && row_is(hold, source_state::mono, "source_handoff") &&
          row_is(scene, source_state::absent, "no_current_nomination", source_slot::hold),
        "The frame record did not name the provider handoff hold");
      // Another provider is another key: its first ready time is its own.
      auto ngx = selected; ngx.provider = provider_kind::ngx; ngx.source_id = 7;
      sunshine_game3d::record_api_depth(record, provider_decision(ngx, {}, false, true, false, fresh, false,
        reason::current_capture), 6, 1500);
      require(scene.key.api == sunshine_game3d::source_api::ngx && scene.key.id == 7 && scene.first_ready_ms == 1500,
        "The frame record carried a first ready time across sources");
      // Without the API path (another API, or API sources turned off), every API row says why.
      sunshine_game3d::api_depth_decision disallowed;
      disallowed.refusal = "provider_disallowed";
      sunshine_game3d::record_api_depth(record, disallowed, 7, 1510);
      require(record.depth_owner == source_slot::generic &&
          row_is(scene, source_state::inactive, "provider_disallowed") &&
          row_is(fg, source_state::inactive, "provider_disallowed") &&
          row_is(hold, source_state::inactive, "provider_disallowed") && !scene.first_ready_ms,
        "The frame record did not name a disallowed API path");

      // Frame generation through the FG view's depth projection: FG On owns
      // its viewport's depth (D1), a generated Present holds its real frame, a
      // silent scope lets SR depth through, and an ambiguous query revokes FG.
      presentation_scope::fg_view source_policy;
      frame_generation_snapshot on;
      on.known = on.enabled = true; on.epoch = metadata.epoch; on.viewport = metadata.viewport; on.generated_frames = 1;
      const auto fg_policy = source_policy.update(frame_generation_query_status::observed, on);
      require(fg_policy.require_frame_generation, "Frame record fixture lost FG On");
      auto fg_retained = previous;
      fg_retained.metadata.frame_generation_input = true; fg_retained.metadata.source_id = (1ull << 63) | 2;
      auto fg_candidate = candidate;
      fg_candidate.metadata.frame_generation_input = true; fg_candidate.metadata.source_id = fg_retained.metadata.source_id;
      auto fg_selected = selected; fg_selected.source_id = fg_retained.metadata.source_id;
      const auto fg_fresh = sunshine_game3d::depth_output::decide_display(fg_selected, fg_candidate, fg_retained, fg_policy, 1600);
      require(fg_fresh.action == action::copy_fresh, "Frame record fixture lost its fresh FG copy");
      sunshine_game3d::record_api_depth(record, provider_decision(fg_selected, fg_policy, false, true, false, fg_fresh,
        true, reason::current_capture), 8, 1600);
      require(record.depth_owner == source_slot::fg_depth && row_is(fg, source_state::ready, "fresh_copy") &&
          !fg.key.id && fg.key.viewport == 2 && fg.first_ready_ms == 1600 &&
          row_is(scene, source_state::inactive, "FG_scope_required"),
        "The frame record did not name FG On's own depth as D1");
      // A generated Present: the real frame's FG copy is held.
      depth_capture::acquisition_decision fg_gap;
      fg_gap.epoch = fg_policy.epoch; fg_gap.viewport = fg_policy.viewport;
      fg_gap.source_id = fg_retained.metadata.source_id;
      fg_retained.metadata.tick = 1600;
      const auto fg_held = sunshine_game3d::depth_output::decide_display(fg_gap, {}, fg_retained, fg_policy, 1610);
      require(fg_held.action == action::hold, "Frame record fixture lost its generated-Present hold");
      sunshine_game3d::record_api_depth(record, provider_decision(fg_gap, fg_policy, false, true, false, fg_held, true,
        reason::fg_scope_missing, depth_capture::status::unavailable, fg_retained.metadata), 9, 1610);
      require(record.depth_owner == source_slot::fg_depth && row_is(fg, source_state::held, "retained_copy") &&
          fg.first_ready_ms == 1600, "The frame record did not name a generated Present's FG hold");
      // A repeated observation keeps the confirmed scope.
      const auto busy = source_policy.update(frame_generation_query_status::observed, on);
      require(busy.require_frame_generation && busy.epoch == fg_policy.epoch, "Frame record fixture lost a repeated FG scope");
      // Silent: the selection runs without FG, and SR depth supplies the viewport.
      const auto sr_fresh = sunshine_game3d::depth_output::decide_display(selected, candidate, {}, {}, 2700);
      sunshine_game3d::record_api_depth(record, provider_decision(selected, busy, true, true, false, sr_fresh, false,
        reason::current_capture), 10, 2700);
      require(record.depth_owner == source_slot::scene_depth && row_is(scene, source_state::ready, "fresh_copy") &&
          row_is(fg, source_state::refused, "FG_scope_silent", source_slot::scene_depth) && fg.epoch == busy.epoch,
        "The frame record did not name a silent FG scope's SR fallback");
      // Silent with no API source: FG keeps the queue in mono, never Generic.
      sunshine_game3d::record_api_depth(record, provider_decision({}, busy, true, true, false, {}, false,
        reason::no_current_nomination), 11, 2710);
      require(record.depth_owner == source_slot::hold && row_is(hold, source_state::mono, "FG_scope_required") &&
          row_is(fg, source_state::refused, "FG_scope_silent", source_slot::hold) &&
          row_is(scene, source_state::absent, "no_current_nomination", source_slot::hold),
        "The frame record did not name a silent FG scope held in mono");
      // Ambiguous: FG input authority is revoked, and its pixels are not reused.
      const auto excluded = source_policy.update(frame_generation_query_status::ambiguous, {});
      const auto refused = sunshine_game3d::depth_output::decide_display(fg_selected, fg_candidate, fg_retained, excluded, 2720);
      require(refused.action == action::invalidate && std::strcmp(refused.reason, "FG_scope_unconfirmed") == 0,
        "Frame record fixture reused unconfirmed FG input");
      sunshine_game3d::record_api_depth(record, provider_decision(fg_selected, excluded, false, true, false, refused,
        true, reason::current_capture), 12, 2720);
      require(record.depth_owner == source_slot::hold &&
          row_is(fg, source_state::pending, "current_capture", source_slot::hold) &&
          row_is(hold, source_state::mono, "FG_scope_unconfirmed") &&
          row_is(scene, source_state::inactive, "FG_input_selected"),
        "The frame record did not name revoked FG input");
      sunshine_game3d::record_api_depth(record, provider_decision(selected, excluded, false, true, false, sr_fresh,
        false, reason::current_capture), 13, 2730);
      require(record.depth_owner == source_slot::scene_depth && row_is(fg, source_state::inactive, "FG_scope_unconfirmed"),
        "The frame record did not name the FG scope revoked as unconfirmed");
    }

    static void copied_depth_provenance() {
      using namespace sunshine_streamline;
      depth_capture::packet packet;
      packet.metadata.provider = sunshine_scene_depth::provider_kind::ngx;
      packet.metadata.resource.native = 100;
      packet.metadata.source_id = 9;
      packet.metadata.sequence = 10472;
      packet.metadata.epoch = 4;
      packet.metadata.projection.direction_supplied = packet.metadata.projection.reversed = true;
      packet.width = 2228; packet.height = 1256;
      packet.area = {0, 0, 2228, 1253};
      packet.queue = 200;
      packet.resource_id = 7;
      sunshine_depth::frame_depth captured;
      captured.resource = {300};
      captured.source_id = 7;
      captured.backup_id = 231;
      captured.frame_index = 11190;
      sunshine_depth::frame_depth out;
      provider::test_describe_copied_depth(out, packet, captured, {500}, {501}, 11193);
      require(out.ready && out.resource.handle == 500 && out.shader_resource.handle == 501 &&
          out.source_resource.handle == 100 && out.provided.sequence == 10472 && out.frame_index == 11193 &&
          out.source_id == 9 && out.width == 2228 && out.height == 1256 && out.active_height == 1253 &&
          out.command_queue == 200 && out.orientation == sunshine_depth::depth_orientation::reversed,
        "Preservation diagnostics replaced the renderer's current display or SDK metadata");
      require(out.backup_id == 231,
        "SDK display publication discarded the preserved depth's copy/content/recording identity");

      // Independent native snapshots do not supply ReShade preservation
      // metadata. An already populated output must not retain the prior copy.
      ++packet.metadata.sequence;
      provider::test_describe_copied_depth(out, packet, {}, {500}, {501}, 11194);
      require(out.ready && out.provided.sequence == 10473 && !out.backup_id,
        "An unobserved native snapshot inherited or invented preservation provenance");
    }

    static void pending_scene_identity() {
      frame_decision_t previous;
      previous.depth_ready = previous.scene.ready = true;
      previous.scene_source = {4, 7, 100, 0};
      previous.scene.basis = 2;
      previous.scene.scale = 300.f;
      previous.scene.zero = {.01f, .25f};
      previous.scene.ui_plane = {sunshine_game3d::ui_plane_mode::screen, .375f};
      previous.scene.raw_range = {.001f, .08f};
      previous.scene.blend = .75f;
      previous.scene.admitted_strength = 40.f;
      for (bool generated : {false, true}) {
        frame_decision_t frame;
        frame.depth_ready = frame.reused_depth = true;
        frame.diagnostics.frame_generation_active = generated;
        frame.scene_source = previous.scene_source;
        restore_reused_scene(frame, previous);
        require(frame.depth_ready && frame.scene.ready && frame.scene.scale == previous.scene.scale &&
            frame.scene.zero == previous.scene.zero && frame.scene.raw_range == previous.scene.raw_range &&
            frame.scene.ui_plane.mode == previous.scene.ui_plane.mode &&
            frame.scene.ui_plane.inverse_depth == previous.scene.ui_plane.inverse_depth &&
            frame.scene.blend == previous.scene.blend && frame.scene.admitted_strength == previous.scene.admitted_strength,
          "Known pending NGX/FG depth did not retain its exact previously admitted scene");
        for (unsigned field = 0; field != frame.scene_source.size(); ++field) {
          auto changed = frame;
          changed.scene = {};
          ++changed.scene_source[field];
          restore_reused_scene(changed, previous);
          require(!changed.depth_ready && !changed.scene.ready &&
              changed.scene.ui_plane.mode == sunshine_game3d::ui_plane_mode::display_fraction &&
              changed.scene.ui_plane.inverse_depth == 0.f &&
              changed.scene.ui.phase == sunshine_game3d::automatic_phase::waiting_for_depth,
            "Held depth inherited geometry from a different epoch/source/capture/viewport");
        }
        auto missing = previous;
        missing.depth_ready = false;
        frame.scene = {};
        restore_reused_scene(frame, missing);
        require(!frame.depth_ready && !frame.scene.ready && frame.gap == depth_gap::reuse_after_gap,
          "A missing previous pair resurrected cached geometry or lost its reason");
        auto other = frame;
        other.depth_ready = true; other.gap = depth_gap::none; other.scene = {};
        ++other.scene_source[1];
        restore_reused_scene(other, previous);
        require(!other.depth_ready && other.gap == depth_gap::reuse_other_source,
          "Reuse refused for another source was not named");
        // The real frame still calibrating its range shows its depth; its generated frames
        // keep that depth and the same not-yet-placed scene instead of turning flat.
        auto calibrating = previous;
        calibrating.scene.ready = false;
        calibrating.scene.ui = {sunshine_game3d::automatic_phase::waiting_for_depth, true};
        frame = {};
        frame.depth_ready = frame.reused_depth = true;
        frame.diagnostics.frame_generation_active = generated;
        frame.scene_source = previous.scene_source;
        restore_reused_scene(frame, calibrating);
        require(frame.depth_ready && !frame.scene.ready && frame.scene.scale == calibrating.scene.scale &&
            frame.scene.ui.phase == calibrating.scene.ui.phase,
          "A generated frame dropped depth that its still-calibrating real frame shows");
      }
    }

    static void camera_missing_holds_projection_scene() {
      frame_decision_t previous;
      previous.depth_ready = previous.scene.ready = true;
      previous.scene_source = {4, 7, 100, 9};
      previous.scene.scale = 12.f; previous.scene.blend = .6f;
      previous.scene.projection = {-2.9e-5f, 5.f};
      previous.scene.projection_ms = 1000;
      sunshine_depth::frame_depth depth;
      depth.ready = true;
      frame_decision_t frame;
      frame.depth_ready = true;
      frame.scene_source = {4, 7, 101, 9}; // A fresh capture of the same source.
      require(hold_projection_scene(frame, previous, depth, 1920, 1080, 1100) && frame.scene.scale == 12.f &&
          frame.scene.blend == .6f && frame.scene.projection == previous.scene.projection && frame.scene.projection_ms == 1000,
        "A capture without its own camera did not keep the projection scene");
      depth.width = depth.height = 100;
      depth.active_width = depth.active_height = 75;
      require(hold_projection_scene(frame, previous, depth, 1920, 1080, 1100) && frame.scene.rect == std::array<float, 4>{0.f, 0.f, .75f, .75f},
        "A capture rendered at another resolution was read with the previous one's rectangle");
      {
        auto wide = previous;
        wide.scene.bars = {0u, 140u};
        auto current = depth;
        current.provided.picture_aspect = 2.4f;
        current.width = current.active_width = 960;
        current.height = current.active_height = 540;
        auto full = frame;
        require(hold_projection_scene(full, wide, current, 1920, 1080, 1100) && full.scene.bars[1] == 0,
          "A held projection kept the old bars on a full-height picture");
        current.active_height = 400;
        auto letterboxed = frame;
        require(hold_projection_scene(letterboxed, full, current, 1920, 1080, 1100) && letterboxed.scene.bars[1] == 140,
          "A held projection needs the current bars in output pixels, even at half resolution");
      }
      const auto refused = [&](auto change, std::uint64_t now, const char *message) {
        auto f = frame; auto p = previous; auto d = depth;
        f.scene = {};
        change(f, p, d);
        require(!hold_projection_scene(f, p, d, 1920, 1080, now) && !f.scene.ready, message);
      };
      refused([](auto &, auto &, auto &d) { d.projection.supplied = true; }, 1100, "A capture with its own camera was held");
      refused([](auto &, auto &, auto &d) { d.projection.encoding = sunshine_scene_depth::depth_encoding::linear_distance; }, 1100,
        "Linear depth needs no camera but was held");
      refused([](auto &, auto &, auto &) {}, 1000 + sunshine_freshness::source_age_ms + 1,
        "A projection scene older than the source age was held");
      {
        // The hold admits its limit (<=, freshness.h).
        auto f = frame;
        f.scene = {};
        require(hold_projection_scene(f, previous, depth, 1920, 1080, 1000 + sunshine_freshness::source_age_ms) && f.scene.ready,
          "A projection scene exactly the source age old was not held");
      }
      refused([](auto &, auto &p, auto &) { p.scene.projection_ms = 0; }, 1100, "A raw-placed scene was held");
      refused([](auto &, auto &p, auto &) { p.depth_ready = false; }, 1100, "A scene was held across a depth gap");
      refused([](auto &f, auto &, auto &) { ++f.scene_source[1]; }, 1100, "Another source's scene was held");
      refused([](auto &f, auto &, auto &) { ++f.scene_source[3]; }, 1100, "Another viewport's scene was held");
      refused([](auto &f, auto &, auto &) { ++f.scene_source[0]; }, 1100, "Another epoch's scene was held");
    }

    // A viewport's FG copy and its SR copy are one camera's depth, each
    // decoded with its own coefficients: a switch between them keeps the
    // placement calibration, the stereo strength and the UI plane's scope
    // (The Witcher 3 11-02: every such switch in play was flat for 1 s and
    // then faded in). Any other source starts its own calibration, and so
    // does the other copy once it brings another projection.
    static void one_camera_keeps_its_placement_across_its_copies() {
      using sunshine_scene_depth::provider_kind;
      runtime_fixture::empty_runtime runtime;
      publisher_t publisher;
      runtime_t proof;
      proof.frame_strength = 37.f;
      proof.width = 1920; proof.height = 1080;
      const auto copy = [](std::uint64_t source_id, double raw_scale, double raw_bias) {
        sunshine_depth::frame_depth depth;
        depth.ready = true;
        depth.provided.provider = provider_kind::streamline;
        depth.provided.epoch = depth.projection.epoch = 3;
        depth.provided.viewport = depth.projection.viewport = 2;
        depth.provided.source_id = source_id;
        depth.provided.sequence = 1; // A provider's capture, not Generic's.
        depth.projection.supplied = true;
        depth.projection.A = -.01;
        depth.projection.B = .2;
        depth.projection.raw_scale = raw_scale;
        depth.projection.raw_bias = raw_bias;
        return depth;
      };
      const auto coefficients = [](const sunshine_depth::frame_depth &depth) {
        const auto &p = depth.projection;
        return sunshine_projection_depth::make(p.encoding, p.A, p.B, p.raw_scale, p.raw_bias);
      };
      // One camera; the FG copy stores its depth inverted.
      const auto sr = copy(0, 1, 0), fg = copy(sunshine_scene_depth::fg_source_id(2), -1, 1);
      std::uint64_t sequence = 0, now = 1000;
      const auto resolve = [&](sunshine_depth::frame_depth depth) {
        depth.provided.sequence = ++sequence;
        depth.provided.tick = now;
        return publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, now);
      };
      // One measured capture of the copy: inverse distances 0.5 to 2 around 1.
      const auto measure = [&](const sunshine_depth::frame_depth &depth) {
        const auto camera = coefficients(depth);
        sunshine_game3d::depth_input::sample measured;
        measured.metadata = depth.provided;
        measured.projection = depth.projection;
        measured.id = ++sequence;
        measured.tick = now;
        const auto raw = [&](float inverse) { return inverse / camera.inverseB + camera.shader_A; };
        measured.range_valid = true;
        measured.range_min = std::min(raw(.5f), raw(2.f));
        measured.range_max = std::max(raw(.5f), raw(2.f));
        auto &m = measured.moments;
        m.supplied = m.valid = true;
        m.A = camera.shader_A; m.inverseB = camera.inverseB;
        m.count = 1920u * 1080u;
        m.sum = double(m.count);
        m.sum_squares = double(m.count) * 1.25;
        m.tiles_x = 32; m.tiles_y = 18;
        return proof.projection_policy.observe(placement_sample(measured), now);
      };
      // Presents of one copy every 50 ms, each measured.
      const auto show = [&](const sunshine_depth::frame_depth &depth, unsigned presents) {
        scene_parameters_t scene;
        for (unsigned i = 0; i != presents; ++i) {
          scene = resolve(depth);
          measure(depth);
          now += 50;
        }
        return scene;
      };
      // The 750 ms calibration, then the 0.5 s fade.
      require(!show(sr, 1).ready && show(sr, 40).blend == 1.f, "The fixture's SR copy did not calibrate and fade in");
      const auto before = resolve(sr);
      const auto same_ui_scope = [&](const sunshine_depth::frame_depth &a, const sunshine_depth::frame_depth &b) {
        const auto scope = [&](const sunshine_depth::frame_depth &depth) {
          return resolve_ui_observation(sunshine_game3d::depth_output::describe(depth), {}, before, 17, now);
        };
        return sunshine_game3d::ui_adaptive::same_scope(scope(a), scope(b));
      };
      // An inverted copy decodes to the same distances up to rounding.
      const auto same = [](float a, float b) { return std::abs(a - b) <= 1e-6f * std::abs(b); };
      const auto kept = [&](const sunshine_depth::frame_depth &to) {
        const auto own = coefficients(to);
        const auto switched = resolve(to);
        require(switched.ready && switched.blend == 1.f && same(switched.scale, before.scale) && same(switched.zero[1], before.zero[1]),
          "A switch between a viewport's FG and SR copies restarted its placement or its fade");
        require(switched.projection == std::array<float, 2>{own.shader_A, own.inverseB},
          "A copy was decoded with the other copy's coefficients");
        require(measure(to) == sunshine_projection_depth::center_status::ready, "The kept calibration refused the new copy's measurement");
        now += 50;
      };
      kept(fg);
      kept(sr);
      require(same_ui_scope(sr, fg), "A switch between a viewport's FG and SR copies restarted the UI plane");
      // Both copies keep their own capture identity: a hold or a reuse never
      // decodes one copy with the other's coefficients.
      require(sunshine_game3d::depth_output::describe(sr).scene_source[1] != sunshine_game3d::depth_output::describe(fg).scene_source[1],
        "A viewport's two copies had one capture identity");
      // The first FG copy can lack its own camera (Resident Evil Requiem and
      // The Witcher 3 at start): that Present is flat, and the next one goes
      // on at the strength and the calibration the camera had.
      auto unpaired = fg;
      unpaired.projection.supplied = false;
      const auto flat = resolve(unpaired);
      require(!flat.ready && flat.blend == 0.f, "A copy without its camera was rendered");
      now += 10;
      kept(fg);
      // A cut to another camera within one copy converges without a restart.
      // At a switch it starts over: the gain learned for the last camera can
      // be far too strong for the new one (Resident Evil Requiem 14:49:54
      // turns FG on at the cut from its menu, near plane 0.1, into play, near
      // plane 0.01, whose gain is a fifth).
      auto cut_fg = fg, cut_sr = sr;
      cut_fg.projection.A = cut_sr.projection.A = -.001;
      cut_fg.projection.B = cut_sr.projection.B = .02;
      const auto cut = resolve(cut_fg);
      require(cut.ready && cut.blend == 1.f && same(cut.scale, before.scale), "A cut within one copy restarted its placement");
      now += 50;
      kept(cut_sr);
      const auto cut_with_switch = resolve(fg);
      require(!cut_with_switch.ready && cut_with_switch.blend == 0.f,
        "Another camera took over the calibration at a switch between the copies");
      require(show(fg, 40).blend == 1.f, "The new camera did not calibrate");
      // One other coefficient is another camera too: with an infinite far
      // plane the offset is always 0, and only the scale has the near plane.
      for (const bool scale : {true, false}) {
        auto other = sr;
        (scale ? other.projection.B : other.projection.A) *= .5;
        require(!resolve(other).ready, "A camera with one other coefficient took over the calibration at a switch");
        require(show(fg, 40).blend == 1.f, "The camera did not calibrate again");
      }
      // Anything else is another camera or another unit.
      auto other_epoch = fg, other_viewport = fg, other_viewports_fg = fg, linear = sr, ngx = sr, other_provider = sr;
      other_epoch.provided.epoch = other_epoch.projection.epoch = 4;
      other_viewport.provided.viewport = other_viewport.projection.viewport = 1;
      other_viewport.provided.source_id = sunshine_scene_depth::fg_source_id(1);
      other_viewports_fg.provided.source_id = sunshine_scene_depth::fg_source_id(1);
      linear.projection.encoding = sunshine_scene_depth::depth_encoding::linear_distance;
      ngx.provided.provider = other_provider.provided.provider = provider_kind::ngx;
      ngx.provided.source_id = sunshine_scene_depth::fg_source_id(2);
      for (const auto *other : {&other_epoch, &other_viewport, &other_viewports_fg, &linear, &ngx, &other_provider}) {
        require(show(sr, 40).blend == 1.f, "The fixture's SR copy did not calibrate again");
        const auto switched = resolve(*other);
        require(!switched.ready && switched.blend == 0.f, "Another source took over the viewport's calibration");
        // The UI plane's scope knows no unit and no provider (an NGX feature's id is never 0).
        require(other == &linear || other == &other_provider || !same_ui_scope(sr, *other), "Another source took over the UI plane's scope");
      }
    }

    static void automatic_raw_and_matrix_resolver(bool native_cropped = false) {
      runtime_fixture::empty_runtime runtime;
      publisher_t publisher;
      runtime_t proof;
      proof.addon_native = native_cropped;
      proof.frame_strength = 37.f;
      proof.width = 1920; proof.height = 1080;
      proof.raw_basis_epoch = 77;
      require(proof.provided_raw_policy.reset(proof.raw_basis_epoch, 1000),
        "NGX resolver fixture could not initialize its raw reference");
      sunshine_depth::frame_depth depth;
      depth.ready = true;
      if (native_cropped) {
        // DLSS may pad an allocation while tagging a slightly shorter active
        // extent. Native constants must carry this rect.
        depth.width = depth.active_width = 2228;
        depth.height = 1256;
        depth.active_height = 1253;
      }
      depth.provided.provider = sunshine_scene_depth::provider_kind::ngx;
      depth.provided.epoch = 3;
      depth.provided.source_id = 9;
      depth.provided.sequence = 1;
      depth.provided.projection.direction_supplied = depth.provided.projection.reversed = true;
      const std::array<float, 4> active_rect{0.f, 0.f, 1.f, 1253.f / 1256.f};
      const auto check_native_crop = [&](const scene_parameters_t &scene, std::uint64_t now) {
        if (!native_cropped) return;
        require(scene.rect == active_rect, "Native scene ignored the active depth rect");
        frame_decision_t frame;
        frame.depth_ready = depth.ready;
        frame.scene = scene;
        // The empty runtime rejects all uniform calls. Native publication must
        // retain the normalized crop and current status.
        publisher_t::publish_frame(&runtime, proof, frame);
        require(proof.frame.prepared && proof.frame.scene.rect == active_rect &&
            sunshine_game3d::query_automatic(&runtime).phase == scene.ui.phase,
          "Native publication dropped the resolved depth crop or calibration status");
      };
      {
        const auto pending = publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, 1000);
        require(!pending.ready && (!native_cropped || pending.rect == active_rect) &&
            pending.ui_plane.mode == sunshine_game3d::ui_plane_mode::display_fraction &&
            pending.ui.phase == sunshine_game3d::automatic_phase::calibrating &&
            pending.ui.scale.basis == sunshine_game3d::automatic_scale_basis::relative_depth &&
            !pending.ui.scale.depth_statistics_valid(),
          "NGX depth did not enter raw calibration with the current render configuration");
      }
      std::array<float, sunshine_raw_scene::grid_width * sunshine_raw_scene::grid_height> raw;
      const auto measure = [&](float value, std::uint64_t now) {
        for (size_t i = 0; i < raw.size(); ++i) raw[i] = value * (i % 2 ? 1.5f : .5f);
        ++depth.provided.sequence;
        depth.provided.tick = now;
        const auto current = sunshine_provided_raw::selected(depth.provided, proof.raw_basis_epoch, true);
        auto sample = sunshine_provided_raw::measured(depth.provided, depth.provided.sequence,
          proof.raw_basis_epoch, raw);
        sample.range_supplied = sample.range_valid = true;
        sample.range_min = value * .5f; sample.range_max = value * 1.5f;
        sample.moments.supplied = sample.moments.valid = true;
        sample.moments.count = native_cropped ? 2228u * 1253u : 1920u * 1080u;
        sample.moments.sum = double(sample.moments.count) * value;
        sample.moments.sum_squares = double(sample.moments.count) * value * value * 1.25;
        sample.moments.tiles_x = 32; sample.moments.tiles_y = 18;
        proof.provided_raw_policy.update(current, &sample, now);
      };
      for (unsigned i = 0; i != 4; ++i) measure(.25f, 1000 + i * 250);
      const auto scene = publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, 1750);
      if (native_cropped) {
        // A picture of 2.39:1 in this 16:9 swapchain leaves bars around a depth of its shape, but not around one
        // of the swapchain's shape, which covers them. The calibration is unchanged.
        using sides = std::array<std::uint32_t, 2>;
        auto wide = depth;
        wide.provided.picture_aspect = 2.39f;
        const auto whole = publisher.resolve_raw_scene(&runtime, proof, wide, sunshine_game3d::depth_output::describe(wide), true, 1750);
        wide.active_height = 932;
        const auto barred = publisher.resolve_raw_scene(&runtime, proof, wide, sunshine_game3d::depth_output::describe(wide), true, 1750);
        require(scene.bars == sides{} && whole.bars == sides{} && barred.bars == sides{0, 138} && barred.ready &&
            barred.rect[3] == 932.f / 1256.f && barred.scale == scene.scale && barred.zero == scene.zero,
          "The scene's bars do not follow the picture's shape in the swapchain and the depth's own");
      }
      const double initial_L = sunshine_scene_gain::render_limits(37.f, 1920, 1080).normalization;
      require(scene.ready && scene.basis == 1 && std::abs(scene.scale - initial_L / .375) < 1e-5 && std::isfinite(scene.zero[1]) &&
          scene.admitted_strength == 37.f,
        "NGX resolver did not retain ready relative stereo");
      require(scene.ui.scale.depth_statistics_valid() && scene.ui.scale.reference_inverse == .375 &&
          scene.ui_plane.mode == sunshine_game3d::ui_plane_mode::display_fraction && scene.ui_plane.inverse_depth == 0.f &&
          scene.ui.scale.has_ui_midpoint && scene.ui.scale.ui_midpoint_inverse == .25f &&
          scene.ui.scale.has_ui_midpoint_target() && scene.ui.scale.target_ui_midpoint_inverse == .25 &&
          scene.ui.scale.mean_inverse == .25 && scene.ui.scale.normalization == initial_L &&
          scene.ui.scale.minimum_inverse == .125 && scene.ui.scale.maximum_inverse == .375 &&
          scene.ui.scale.mean_square_inverse == .078125 && scene.ui.scale.depth_pixel_count > 0 &&
          scene.ui.scale.depth_tiles_x == 32 && scene.ui.scale.depth_tiles_y == 18,
        "NGX resolver lost accepted oriented depth statistics");
      check_native_crop(scene, 1750);
      measure(.125f, 2000);
      proof.frame_strength = 83.f;
      const auto tracking = publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, 2000);
      require(tracking.ready && tracking.scale > scene.scale && tracking.scale <= scene.scale * std::exp2(.25) * (1. + 2e-7) &&
          tracking.admitted_strength == 83.f,
        "NGX resolver stopped bounded live range learning or failed to admit current strength");
      require(tracking.ui.scale.depth_statistics_valid() && tracking.ui.scale.reference_inverse == .1875 &&
          tracking.ui.scale.mean_inverse == .125 && tracking.ui.scale.normalization == initial_L &&
          tracking.ui.scale.minimum_inverse == .0625 && tracking.ui.scale.maximum_inverse == .1875,
        "NGX resolver derived measured statistics from smoothed scale");

      proof.width = 1080; proof.height = 1920;
      const auto portrait = publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, 2000);
      const double portrait_L = sunshine_scene_gain::render_limits(83.f, 1080, 1920).normalization;
      require(portrait.ready && portrait.ui.scale.depth_statistics_valid() &&
          portrait.ui.scale.reference_inverse == tracking.ui.scale.reference_inverse &&
          portrait.ui.scale.mean_inverse == tracking.ui.scale.mean_inverse &&
          portrait.ui.scale.normalization == portrait_L && portrait_L != initial_L &&
          std::abs(portrait.ui.scale.target_value - portrait_L / .1875) < 1e-5 &&
          portrait.scale == tracking.scale && portrait.zero == tracking.zero,
        "Output aspect change altered captured depth or zero instead of updating only normalization and the gain target");
      proof.width = 1920; proof.height = 1080;
      proof.frame_strength = 0.f;
      const auto zero_strength_resize = publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, 2000);
      require(zero_strength_resize.ready && zero_strength_resize.admitted_strength == 0.f &&
          zero_strength_resize.ui.scale.depth_statistics_valid() && zero_strength_resize.ui.scale.has_target() &&
          zero_strength_resize.ui.scale.reference_inverse == portrait.ui.scale.reference_inverse &&
          zero_strength_resize.ui.scale.mean_inverse == portrait.ui.scale.mean_inverse &&
          zero_strength_resize.ui.scale.normalization == initial_L &&
          std::abs(zero_strength_resize.ui.scale.target_value - initial_L / .1875) < 1e-5 &&
          zero_strength_resize.ui.scale.target_value != portrait.ui.scale.target_value &&
          zero_strength_resize.scale == portrait.scale && zero_strength_resize.zero == portrait.zero,
        "Zero-strength resize kept a stale normalization target or moved the held gain and zero");
      proof.frame_strength = 83.f;

      depth.projection.supplied = true;
      depth.projection.epoch = 3;
      depth.projection.A = -.01;
      depth.projection.B = .2;
      proof.projection_domain = {3, 0};
      proof.projection_policy.reset(proof.projection_domain, 2000);
      const auto coefficients = sunshine_projection_depth::make(depth.projection.A, depth.projection.B);
      {
        const auto pending = publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, 2000);
        require(!pending.ready && (!native_cropped || pending.rect == active_rect) &&
            pending.ui.phase == sunshine_game3d::automatic_phase::calibrating &&
            pending.ui.scale.basis == sunshine_game3d::automatic_scale_basis::camera_matrix &&
            !pending.ui.scale.depth_statistics_valid(),
          "Camera depth did not enter projection calibration with the current render configuration");
      }
      for (unsigned i = 0; i != 4; ++i) {
        sunshine_projection_depth::sample sample;
        sample.id = i + 1;
        sample.capture_ms = 2001 + i * 250;
        sample.logical_domain = proof.projection_domain;
        sample.projection = coefficients;
        for (size_t j = 0; j < sample.raw.size(); ++j) sample.raw[j] = j % 2 ? .375f : .125f;
        sample.range_supplied = sample.range_valid = true;
        sample.range_min = .125f; sample.range_max = .375f;
        const float far_value = (.125f-coefficients.shader_A)*coefficients.inverseB;
        const float near_value = (.375f-coefficients.shader_A)*coefficients.inverseB;
        sample.moments.supplied = sample.moments.valid = true;
        sample.moments.A = coefficients.shader_A; sample.moments.inverseB = coefficients.inverseB;
        sample.moments.count = native_cropped ? 2228u * 1253u : 1920u * 1080u;
        sample.moments.sum = double(sample.moments.count) * (double(far_value)+near_value) * .5;
        sample.moments.sum_squares = double(sample.moments.count) * (double(far_value)*far_value+double(near_value)*near_value) * .5;
        sample.moments.tiles_x = 32; sample.moments.tiles_y = 18;
        proof.projection_policy.observe(sample, sample.capture_ms);
      }
      proof.frame_strength = 71.f;
      const auto matrix = publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, 2751);
      const float expected_far = (.125f - coefficients.shader_A) * coefficients.inverseB;
      const float expected_near = (.375f - coefficients.shader_A) * coefficients.inverseB;
      require(matrix.ready && matrix.basis == 0 && matrix.projection[0] == coefficients.shader_A &&
          matrix.projection[1] == coefficients.inverseB && std::isfinite(matrix.zero[1]) &&
          std::abs(matrix.scale - initial_L / expected_near) < 2e-5 && matrix.admitted_strength == 71.f,
        "Associated matrix did not take precedence over the relative-depth reference");
      require(matrix.ui.scale.depth_statistics_valid() && matrix.ui.scale.minimum_inverse == expected_far &&
          matrix.ui_plane.mode == sunshine_game3d::ui_plane_mode::display_fraction && matrix.ui_plane.inverse_depth == 0.f &&
          matrix.ui.scale.has_ui_midpoint && matrix.ui.scale.ui_midpoint_inverse == float((double(expected_far) + expected_near) * .5) &&
          matrix.ui.scale.has_ui_midpoint_target() &&
          matrix.ui.scale.target_ui_midpoint_inverse == (double(expected_far) + expected_near) * .5 &&
          matrix.ui.scale.maximum_inverse == expected_near &&
          matrix.ui.scale.reference_inverse == expected_near &&
          matrix.ui.scale.mean_inverse == (double(expected_far) + expected_near) * .5 &&
          matrix.ui.scale.normalization == initial_L &&
          matrix.ui.scale.depth_pixel_count > 0 && matrix.ui.scale.depth_tiles_x == 32 &&
          matrix.ui.scale.mean_square_inverse > 0.,
        "Camera resolver did not publish captured projection statistics in zero-plane units");
      check_native_crop(matrix, 2751);
      // Explicit linear distance routes independently of camera evidence.
      depth.projection.supplied = false;
      depth.projection.encoding = sunshine_scene_depth::depth_encoding::linear_distance;
      depth.projection.A = depth.projection.B = NAN;
      auto linear = publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, 3000);
      require(!linear.ready && linear.basis == 2 &&
          linear.ui.scale.basis == sunshine_game3d::automatic_scale_basis::linear_distance &&
          linear.ui.phase == sunshine_game3d::automatic_phase::calibrating,
        "Linear input required a fake camera or entered the affine raw fallback");
      if (native_cropped) {
        const auto logical_domain = proof.projection_domain;
        for (unsigned i = 0; i != 4; ++i) {
          sunshine_projection_depth::sample sample;
          sample.id = i + 1; sample.capture_ms = 3001 + i * 250;
          sample.logical_domain = logical_domain;
          sample.projection = sunshine_projection_depth::make_linear();
          sample.range_supplied = sample.range_valid = true;
          sample.range_min = 2.f; sample.range_max = 8.f;
          auto &m = sample.moments;
          m.supplied = m.valid = true; m.encoding = depth.projection.encoding;
          m.A = 0.f; m.inverseB = 1.f; m.count = 2228u * 1253u;
          m.sum = double(m.count) * .3125;
          m.sum_squares = double(m.count) * .1328125;
          m.tiles_x = 32; m.tiles_y = 18;
          proof.projection_policy.observe(sample, sample.capture_ms);
        }
        linear = publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, 3751);
        require(linear.ready && linear.basis == 2 && linear.projection == std::array<float, 2>{0.f, 1.f} &&
            linear.ui.scale.minimum_inverse == .125 && linear.ui.scale.maximum_inverse == .5 &&
            !linear.ui.scale.has_projection_conversion,
          "Linear depth did not publish calibrated reciprocal geometry without camera matrices");
        check_native_crop(linear, 3751);
        ++depth.provided.source_id;
        const auto handoff = publisher.resolve_raw_scene(&runtime, proof, depth, sunshine_game3d::depth_output::describe(depth), true, 4000);
        require(!handoff.ready && !(proof.projection_domain == logical_domain),
          "New feature generation inherited another source's inverse-distance calibration");
      }
      // FG switches: NGX keeps its raw reference across a Streamline present
      // without depth and across the projection path, but renders again only
      // after a target captured after its return.
      {
        using phase = sunshine_game3d::automatic_phase;
        runtime_t fg;
        fg.addon_native = native_cropped;
        fg.frame_strength = 37.f;
        fg.width = 1920; fg.height = 1080;
        fg.raw_basis_epoch = 78;
        require(fg.provided_raw_policy.reset(fg.raw_basis_epoch, 10000),
          "FG round-trip fixture could not initialize its raw reference");
        sunshine_depth::frame_depth ngx;
        ngx.ready = true;
        ngx.provided.provider = sunshine_scene_depth::provider_kind::ngx;
        ngx.provided.epoch = 3;
        ngx.provided.source_id = 9;
        ngx.provided.sequence = 40843;
        ngx.provided.feedback.revision = 4;
        ngx.provided.projection.direction_supplied = ngx.provided.projection.reversed = true;
        sunshine_depth::frame_depth sl;
        sl.provided.provider = sunshine_scene_depth::provider_kind::streamline;
        sl.provided.epoch = 4;
        sl.provided.viewport = 1;
        sl.provided.source_id = (std::uint64_t{1} << 63) | 1;
        sl.provided.sequence = 13247;
        sl.provided.projection.direction_supplied = sl.provided.projection.reversed = true;
        auto camera = ngx;
        camera.projection.supplied = true;
        camera.projection.epoch = 3;
        camera.projection.A = -.01;
        camera.projection.B = .2;
        const auto fg_sample = [&](float value, std::uint64_t now) {
          for (size_t i = 0; i < raw.size(); ++i) raw[i] = value * (i % 2 ? 1.5f : .5f);
          ++ngx.provided.sequence;
          ngx.provided.tick = now;
          const auto current = sunshine_provided_raw::selected(ngx.provided, fg.raw_basis_epoch, true);
          auto sample = sunshine_provided_raw::measured(ngx.provided, ngx.provided.sequence, fg.raw_basis_epoch, raw);
          sample.range_supplied = sample.range_valid = true;
          sample.range_min = value * .5f; sample.range_max = value * 1.5f;
          sample.moments.supplied = sample.moments.valid = true;
          sample.moments.count = 1920u * 1080u;
          sample.moments.sum = double(sample.moments.count) * value;
          sample.moments.sum_squares = double(sample.moments.count) * value * value * 1.25;
          sample.moments.tiles_x = 32; sample.moments.tiles_y = 18;
          fg.provided_raw_policy.update(current, &sample, now);
        };
        const auto resolve = [&](sunshine_depth::frame_depth &d, std::uint64_t now) {
          ++d.provided.sequence;
          d.provided.tick = now;
          return publisher.resolve_raw_scene(&runtime, fg, d, sunshine_game3d::depth_output::describe(d), true, now);
        };
        // The return is resolved before any packet captured after it completes.
        const auto expect_retained = [&](const scene_parameters_t &back, float scale, const char *message) {
          require(!back.ready && back.blend == 0.f && back.scale == scale && scale > 0.f &&
              back.ui.phase == phase::waiting_for_depth, message);
        };
        resolve(ngx, 10000); // Binds NGX and applies the current render budget.
        for (unsigned i = 0; i != 4; ++i) fg_sample(.25f, 10000 + i * 250);
        const auto retained = publisher.resolve_raw_scene(&runtime, fg, ngx, sunshine_game3d::depth_output::describe(ngx), true, 10750);
        require(retained.ready && std::abs(retained.scale - initial_L / .375) < 1e-5,
          "FG round-trip fixture did not calibrate NGX");

        // FG on: the first Streamline present carries no depth yet.
        const auto fg_on = resolve(sl, 11000);
        require(!fg_on.ready && fg_on.ui.phase == phase::waiting_for_depth,
          "Streamline present without depth rendered raw stereo");
        // FG off 35 s later with a newer NGX revision.
        ngx.provided.sequence += 9000;
        ngx.provided.feedback.revision = 5;
        expect_retained(resolve(ngx, 46000), retained.scale,
          "Returning NGX rendered without a fresh target or lost its retained reference");
        fg_sample(.125f, 46010);
        auto resumed = publisher.resolve_raw_scene(&runtime, fg, ngx, sunshine_game3d::depth_output::describe(ngx), true, 46010);
        require(resumed.ready && resumed.ui.phase == phase::ready && resumed.scale == retained.scale && resumed.blend == 0.f,
          "First fresh NGX target restarted calibration, credited the absence or skipped the re-entry fade");
        fg_sample(.125f, 46110);
        resumed = publisher.resolve_raw_scene(&runtime, fg, ngx, sunshine_game3d::depth_output::describe(ngx), true, 46110);
        require(resumed.ready && resumed.scale > retained.scale &&
            resumed.scale <= retained.scale * std::exp2(.1) * (1. + 1e-6) && resumed.blend == .2f,
          "Retained NGX reference did not resume bounded adaptation and the 0.5 s fade");

        // FG on again, with every FG present on the projection path (no raw SL frame).
        camera.provided.sequence = ngx.provided.sequence;
        require(!resolve(camera, 46200).ready, "Projection fixture was ready without calibration");
        ngx.provided.sequence += 9000;
        expect_retained(resolve(ngx, 81200), resumed.scale,
          "Return from the projection path rendered NGX's old target");
        fg_sample(.125f, 81210);
        const auto after_projection = publisher.resolve_raw_scene(&runtime, fg, ngx, sunshine_game3d::depth_output::describe(ngx), true, 81210);
        require(after_projection.ready && after_projection.scale == resumed.scale && after_projection.blend == 0.f,
          "Return from the projection path did not resume from a fresh target");

        // A fixture Recenter on the projection path discards retained raw encodings.
        publish_automatic_ui(&runtime, {phase::ready, true});
        require(sunshine_game3d::recalibrate_automatic(&runtime), "FG round-trip fixture could not queue Recenter");
        camera.provided.sequence = ngx.provided.sequence;
        resolve(camera, 81300);
        const auto recentered = resolve(ngx, 81400);
        require(!recentered.ready && recentered.scale == 0.f && recentered.ui.phase == phase::calibrating,
          "Projection-path Recenter kept a retained raw reference");
        clear_automatic_ui(&runtime);
      }
    }

    static void session_teardown_ownership() {
      using phase = sunshine_game3d::automatic_phase;
      auto &session = addon_session();
      const auto runtime = owner();
      unsigned cleanup_calls = 0, reentrant_calls = 0;
      for (unsigned run = 0; run != 2; ++run) {
        session.publisher = std::make_unique<publisher_t>();
        require(session.publisher->init(), "Reinitialized session could not create its own publisher mapping");
        require(session.begin(), "Clean session rejected initialization");
        publish_automatic_ui(runtime, {phase::ready, true});
        const auto cleanup = [&] {
          ++cleanup_calls;
          require(!session.publisher && session.lifecycle.load() == addon_session_t::phase::stopping,
            "Session teardown retained a competing public owner");
          require(!session.end([&] { ++reentrant_calls; }), "Reentrant session teardown claimed ownership twice");
          require(!session.begin(), "Session accepted reinitialization before old resources finished disposal");
        };
        require(session.end(cleanup) && !session.end(cleanup), "Repeated session teardown was not idempotent");
        require(!session.publisher && session.lifecycle.load() == addon_session_t::phase::inactive &&
            sunshine_game3d::query_automatic(runtime).phase == phase::unavailable,
          "Explicit session teardown failed to release publisher and UI state");
      }
      require(cleanup_calls == 2 && reentrant_calls == 0, "Session cleanup count did not match initialized sessions");
    }
    static inline unsigned guarded_calls{};
    static bool guarded_operation(unsigned &value) { ++guarded_calls; ++value; return true; }
    static void process_detach_lifetime() {
      unsigned value = 0;
      require(sunshine_addon_lifetime::guarded<guarded_operation>(value) && value == 1 && guarded_calls == 1,
        "Live callback guard changed forwarding, reference arguments or return value");
      using phase = sunshine_game3d::automatic_phase;
      const auto runtime = owner();
      publish_automatic_ui(runtime, {phase::ready, true});
      ::publisher = std::make_unique<publisher_t>();
      auto *before = ::publisher.get();
      DllMain(nullptr, DLL_PROCESS_DETACH, reinterpret_cast<void *>(1));
      require(sunshine_addon_lifetime::stopping(), "DLL detach did not fence callbacks before C++ cleanup");
      require(!sunshine_addon_lifetime::guarded<guarded_operation>(value) && value == 1 && guarded_calls == 1,
        "Detached callback entered destroyed owner or cancelled a host operation");
      // These poison addresses must never be inspected by a fenced callback.
      sunshine_addon_lifetime::guarded<on_destroy>(reinterpret_cast<api::effect_runtime *>(1));
      AddonUninit(nullptr, nullptr);
      require(::publisher.get() == before, "Late ReShade AddonUninit destroyed the publisher twice");
      ::publisher.reset();
      sunshine_addon_lifetime::detaching.store(false, std::memory_order_release); // Isolated fixture only.
      require(sunshine_game3d::query_automatic(runtime).phase == phase::ready,
        "Process-detach publisher destructor accessed UI owners that may already be destroyed");
      { publisher_t normal_unload; }
      require(sunshine_game3d::query_automatic(runtime).phase == phase::unavailable,
        "Ordinary publisher unload stopped cleaning its live UI owners");
    }
    static void automatic_ui_lifetime() {
      using phase = sunshine_game3d::automatic_phase;
      const auto runtime = owner();
      clear_automatic_ui(runtime);
      require(sunshine_game3d::query_automatic(runtime).phase == phase::unavailable,
        "New runtime inherited automatic UI state");
      require(!sunshine_game3d::recalibrate_automatic(runtime), "Unavailable runtime accepted recalibration");
      publish_automatic_ui(runtime, {phase::ready, true});
      require(sunshine_game3d::recalibrate_automatic(runtime), "Ready runtime rejected recalibration");
      publish_automatic_ui(runtime, {phase::ready, true});
      require(sunshine_game3d::query_automatic(runtime).phase == phase::calibrating &&
              !sunshine_game3d::recalibrate_automatic(runtime), "Pending action was overwritten or duplicated");
      require(take_recalibration(runtime) && !take_recalibration(runtime), "Recalibration not consumed exactly once");
      publish_automatic_ui(runtime, {phase::suspended, true});
      require(sunshine_game3d::recalibrate_automatic(runtime), "Changed basis cannot be explicitly recalibrated");
      publisher_t publisher;
      publisher.invalidate(runtime, false);
      require(!take_recalibration(runtime) && sunshine_game3d::query_automatic(runtime).phase == phase::unavailable,
        "Effect reload retained a pending action or stale status");
      publish_automatic_ui(runtime, {phase::waiting_for_depth, false});
      publisher.invalidate(runtime, true);
      require(sunshine_game3d::query_automatic(runtime).phase == phase::unavailable,
        "Destroyed runtime left UI state for a reused address");
      {
        publisher_t reloaded;
        publish_automatic_ui(runtime, {phase::ready, true});
        require(sunshine_game3d::recalibrate_automatic(runtime), "Reload fixture could not queue action");
      }
      require(!take_recalibration(runtime) && sunshine_game3d::query_automatic(runtime).phase == phase::unavailable,
        "Publisher teardown retained status/action in a pinned module");
    }

    static api::effect_runtime *owner() {
      static runtime_fixture::empty_runtime runtime;
      return &runtime;
    }

    // reshade_bridge::window_owner over hand-made chains: the fake window model.
    static void window_owner_model() {
      namespace owner = reshade_bridge::window_owner;
      const owner::rect_t client {0, 0, 1920, 1080};
      constexpr std::uint32_t pid = 7;
      owner::chain_t exact;
      exact.count = 2;
      exact.complete = exact.visible = true;
      exact.links[0] = {0x20, pid, client, true, false};
      exact.links[1] = {0x10, pid, client, true, false};
      const auto verdict = [&](const owner::chain_t &chain) {
        return owner::classify(chain, 0x10, pid, client);
      };
      require(verdict(exact) == owner::verdict::owner, "An exact child of the foreground root does not own it");
      auto chain = exact;
      chain.links[0].client.right -= 1;
      require(verdict(chain) == owner::verdict::partial, "A partial child owned the foreground");
      chain = exact;
      chain.links[0].process_id = pid + 1;
      require(verdict(chain) == owner::verdict::other_process, "A child of another process owned the foreground");
      chain = exact;
      chain.links[1].process_id = pid + 1;
      require(verdict(chain) == owner::verdict::other_process, "A child under a root of another process owned the foreground");
      chain = exact;
      chain.links[1].window = 0x11;
      require(verdict(chain) == owner::verdict::not_foreground, "A child re-parented under another root owned the foreground");
      chain = exact;
      chain.visible = false;
      require(verdict(chain) == owner::verdict::not_visible, "A hidden child owned the foreground");
      chain = exact;
      chain.links[0].overlapped = true;
      require(verdict(chain) == owner::verdict::overlapped, "A child overlapped by a sibling (another covering swapchain) owned the foreground");
      chain = exact;
      chain.links[1].overlapped = true;
      require(verdict(chain) == owner::verdict::owner, "Top-level siblings of the root changed the ownership of its child");
      chain = exact;
      chain.complete = false;
      require(verdict(chain) == owner::verdict::incomplete, "An incomplete chain owned the foreground");
      chain = exact;
      chain.links[0].queried = false;
      require(verdict(chain) == owner::verdict::incomplete, "A failed query owned the foreground");
      require(owner::classify(exact, 0x10, pid, {}) == owner::verdict::partial, "An empty expected area was covered");
      // A sibling popup is a top-level window of its own, never a child; nor is no window.
      owner::chain_t popup;
      popup.count = 1;
      popup.complete = popup.visible = true;
      popup.links[0] = {0x30, pid, client, true, false};
      require(verdict(popup) == owner::verdict::not_child && verdict(owner::chain_t {}) == owner::verdict::not_child,
        "A top-level popup or a missing window was judged as a child");
      // A grandchild owns the root through an exact container, and not through one that clips it.
      chain = exact;
      chain.count = 3;
      chain.links[2] = exact.links[1];
      chain.links[1] = {0x15, pid, client, true, false};
      require(verdict(chain) == owner::verdict::owner, "A grandchild through an exact container does not own the foreground");
      chain.links[1].client.bottom -= 2;
      require(verdict(chain) == owner::verdict::partial, "A grandchild through a clipping container owned the foreground");
      std::puts("PASS: window owner model (exact, partial, other process, re-parented, hidden, overlapped, popup, nested)");
    }

    static HWND owner_test_window(DWORD style, DWORD extended, int x, int y, int width, int height, HWND parent) {
      static const ATOM registered = [] {
        WNDCLASSW window_class {};
        window_class.lpfnWndProc = DefWindowProcW;
        window_class.hInstance = GetModuleHandleW(nullptr);
        window_class.lpszClassName = L"SunshineWindowOwnerTest";
        return RegisterClassW(&window_class);
      }();
      require(registered != 0, "Window owner test class registration failed");
      return CreateWindowExW(extended, L"SunshineWindowOwnerTest", L"", style, x, y, width, height, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    }

    // The same rule over real windows: off-screen, never activated, never in the taskbar.
    static void window_owner_native() {
      namespace owner = reshade_bridge::window_owner;
      constexpr DWORD popup_style = WS_POPUP, popup_extended = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
      const HWND root = owner_test_window(popup_style, popup_extended, -20000, -20000, 320, 180, nullptr);
      const HWND other_root = owner_test_window(popup_style, popup_extended, -19000, -20000, 320, 180, nullptr);
      require(root && other_root, "Window owner test roots were not created");
      ShowWindow(root, SW_SHOWNOACTIVATE);
      ShowWindow(other_root, SW_SHOWNOACTIVATE);
      const HWND child = owner_test_window(WS_CHILD | WS_VISIBLE, 0, 0, 0, 320, 180, root);
      require(child != nullptr, "Window owner test child was not created");
      const auto verdict = [&](HWND window) {
        RECT rect {};
        GetClientRect(root, &rect);
        MapWindowPoints(root, nullptr, reinterpret_cast<POINT *>(&rect), 2);
        return owner::classify(owner::query(window), reinterpret_cast<std::uintptr_t>(root), GetCurrentProcessId(), {rect.left, rect.top, rect.right, rect.bottom});
      };
      require(verdict(child) == owner::verdict::owner, "A native child covering a borderless root does not own it");
      require(verdict(root) == owner::verdict::not_child, "A native root was judged as a child");
      // Two covering children (two child swapchains) overlap each other; a hidden one does not.
      const HWND second = owner_test_window(WS_CHILD | WS_VISIBLE, 0, 0, 0, 320, 180, root);
      require(verdict(child) == owner::verdict::overlapped && verdict(second) == owner::verdict::overlapped,
        "Two covering native children were not ambiguous");
      ShowWindow(second, SW_HIDE);
      require(verdict(child) == owner::verdict::owner, "A hidden sibling made a native child ambiguous");
      DestroyWindow(second);
      SetWindowPos(child, nullptr, 0, 0, 320, 170, SWP_NOZORDER | SWP_NOACTIVATE);
      require(verdict(child) == owner::verdict::partial, "A resized native child still owned the root");
      SetWindowPos(child, nullptr, 0, 0, 320, 180, SWP_NOZORDER | SWP_NOACTIVATE);
      ShowWindow(child, SW_HIDE);
      require(verdict(child) == owner::verdict::not_visible, "A hidden native child owned the root");
      ShowWindow(child, SW_SHOWNA);
      SetParent(child, other_root);
      require(verdict(child) == owner::verdict::not_foreground, "A native child re-parented under another root owned the first");
      SetParent(child, root);
      require(verdict(child) == owner::verdict::owner, "A native child returned to its root does not own it");
      // An owned popup is a top-level window, not a sibling of the child.
      const HWND popup = owner_test_window(popup_style, popup_extended, -20000, -20000, 320, 180, root);
      ShowWindow(popup, SW_SHOWNOACTIVATE);
      require(verdict(popup) == owner::verdict::not_child && verdict(child) == owner::verdict::owner,
        "An owned popup was judged as a child or as a sibling of the child");
      // No foreground window (the secure desktop): a top-level swapchain window is still not a
      // child, so the exporter never names it as presenting under foreground window 0.
      require(child_window_verdict(root, nullptr) == owner::verdict::not_child &&
        child_window_verdict(child, nullptr) == owner::verdict::not_foreground,
        "Without a foreground window a top-level swapchain window was judged as a child");

      // The exporter: the runtime presenting to the child owns the foreground root; a second
      // runtime presenting to the root itself makes both ambiguous.
      struct window_runtime : runtime_fixture::empty_runtime {
        HWND window = nullptr;
        void *get_hwnd() const override { return window; }
      };
      window_runtime on_child, on_root;
      on_child.window = child;
      on_root.window = root;
      {
        publisher_t publisher;
        const HWND foreground = test_foreground_window.exchange(root, std::memory_order_acq_rel);
        std::lock_guard<std::mutex> lock(publisher.mutex_);
        publisher.runtimes_[&on_child];
        require(publisher.owns_foreground_locked(&on_child, child, true), "The exporter refused a child swapchain covering the foreground root");
        publisher.runtimes_[&on_root];
        require(!publisher.owns_foreground_locked(&on_child, child, true) && !publisher.owns_foreground_locked(&on_root, root, true),
          "The exporter accepted a child swapchain and a root swapchain that both cover the foreground");
        // The root's ambiguity clears when the child's runtime goes, and a recurrence is a new
        // change that is reported again.
        require(publisher.window_report_.window == root && std::string_view(publisher.window_report_.reason) == "ambiguous",
          "The exporter did not report a top-level swapchain window's ambiguity");
        publisher.runtimes_.erase(&on_child);
        require(publisher.owns_foreground_locked(&on_root, root, true), "The exporter refused the foreground root once it was unambiguous");
        publisher.runtimes_[&on_child];
        publisher.window_report_.next_log = ~0ull;  // Keep the change pending, not logged.
        const auto changes = publisher.window_report_.changes;
        require(!publisher.owns_foreground_locked(&on_root, root, true) && publisher.window_report_.changes == changes + 1 &&
          publisher.window_report_.pending, "A recurring ambiguity of a top-level swapchain window was not reported again");
        publisher.runtimes_.erase(&on_root);
        SetWindowPos(child, nullptr, 0, 0, 160, 180, SWP_NOZORDER | SWP_NOACTIVATE);
        require(!publisher.owns_foreground_locked(&on_child, child, true), "The exporter accepted a partial child swapchain");
        test_foreground_window.store(foreground, std::memory_order_release);
        publisher.runtimes_.clear();
      }
      DestroyWindow(popup);
      DestroyWindow(child);
      DestroyWindow(other_root);
      DestroyWindow(root);
      std::puts("PASS: window owner on native windows (child, two children, resize, hide, re-parent, popup) and exporter ambiguity");
    }

    static void activate(publisher_t &publisher, bool rendered = true) {
      auto metadata = publisher.ring_.identity_;
      metadata.window = reinterpret_cast<std::uint64_t>(observed_foreground_window());
      metadata.generation = 1;
      publisher.runtimes_[owner()].rendered_since_present = rendered;
      publisher.ring_.publish(metadata, true, owner());
    }

    static std::unique_ptr<generation_t> pending_generation() {
      auto generation = std::make_unique<generation_t>();
      generation->backend = api::device_api::d3d12;
      generation->runtime = generation->owner_runtime = owner();
      generation->id = 1;
      generation->nonce = 42;
      generation->last_submitted = 1;
      generation->native_swapchain = 99;
      generation->pending_slot = 0;
      generation->pending_qpc = 1234;
      return generation;
    }

    static void present_invalidation() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      activate(publisher);
      publisher.present(owner());
      require(publisher.ring_.shared_->metadata.generation == 1, "executing technique was invalidated");
      // A paused game has no callback and retains this valid frame. A new Present without
      // an executing technique is an explicit disable/failure and invalidates immediately.
      publisher.present(owner());
      require(publisher.ring_.shared_->metadata.generation == 0, "disabled technique retained a stale image");
      const auto sequence = publisher.ring_.shared_->metadata_sequence;
      publisher.present(owner());
      require(publisher.ring_.shared_->metadata_sequence == sequence, "inactive metadata was rewritten each present");
      activate(publisher, false);
      publisher.ring_.shared_->metadata.generation = 0;
      publisher.present(owner());
      require(!publisher.ring_.shared_->metadata.window, "consumer-free discovery identity remained active after disable");
    }

    static void contended_reload() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      activate(publisher);
      std::promise<void> entered;
      auto started = entered.get_future();
      std::unique_lock<std::mutex> lock(publisher.mutex_);
      auto invalidation = std::async(std::launch::async, [&] {
        entered.set_value();
        publisher.invalidate(owner(), false);
      });
      started.wait();
      require(invalidation.wait_for(std::chrono::milliseconds(25)) == std::future_status::timeout, "contended reload silently dropped its invalidation");
      lock.unlock();
      invalidation.get();
      require(!publisher.ring_.published_runtime_, "reload retained published runtime proof");
      require(!publisher.ring_.shared_->metadata.generation, "reload retained published metadata");
    }

    // A second swapchain's Present holds the publisher for a whole render. This
    // Present waits for it, as at its other steps: one that prepared or
    // exported nothing would end the export (present_without_render).
    static void contended_present() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      activate(publisher);
      const auto contended = [&](const char *message, const auto &call) {
        std::promise<void> entered;
        auto started = entered.get_future();
        std::unique_lock<std::mutex> lock(publisher.mutex_);
        auto step = std::async(std::launch::async, [&] {
          entered.set_value();
          call();
        });
        started.wait();
        const auto status = step.wait_for(std::chrono::milliseconds(25));
        lock.unlock();
        step.get();
        require(status == std::future_status::timeout, message);
      };
      contended("a busy publisher skipped this Present's export", [&] { publisher.frame(owner(), nullptr, {}); });
      // An unprepared frame is the first thing an export refuses.
      require(!publisher.ring_.shared_->metadata.generation, "the delayed export did not run");
      contended("a busy publisher skipped this Present's depth preparation", [&] { publisher.prepare_native_depth(owner()); });
      require(publisher.runtimes_[owner()].frame.prepared, "the delayed depth preparation did not run");
    }

    static void overlay_reload() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      activate(publisher);
      const auto before_open = publisher.ring_.shared_->metadata_sequence;
      publisher.set_overlay_open(owner(), true);
      require(publisher.overlay_open(owner()) && publisher.ring_.shared_->metadata.generation == 1, "overlay opening discarded live stereo proof");
      require(publisher.ring_.shared_->metadata_sequence == before_open, "overlay opening churned metadata without a source change");
      publisher.set_overlay_open(owner(), false);
      require(!publisher.overlay_open(owner()) && publisher.ring_.shared_->metadata.generation == 1, "overlay closing discarded live stereo proof");
      require(publisher.ring_.shared_->metadata_sequence == before_open, "overlay closing churned metadata without a source change");
      publisher.set_overlay_open(owner(), true);
      publisher.invalidate(owner(), false);
      require(publisher.overlay_open(owner()), "shader reload forgot that the overlay is open");
      require(!publisher.ring_.shared_->metadata.generation, "shader reload retained stale stereo proof while overlay was open");
      publisher.set_overlay_open(owner(), false);
      require(!publisher.overlay_open(owner()) && !publisher.ring_.shared_->metadata.generation, "overlay close must permit a fresh technique rather than restore stale metadata");
      publisher.set_overlay_open(owner(), true);
      publisher.invalidate(owner(), true);
      require(!publisher.overlay_open(owner()), "runtime destruction retained overlay state across pointer reuse");
      require(publisher.runtimes_.empty(), "runtime destruction retained its native owner");
    }

    static void normalized_ui_input_preserves_source_authority() {
      using namespace sunshine_game3d;
      // The UI projection of the process's FG view (fg_view::ui).
      sunshine_streamline::presentation_scope::fg_view view;
      sunshine_streamline::frame_generation_snapshot fg_on;
      fg_on.known = fg_on.enabled = true; fg_on.generated_frames = 1; fg_on.viewport = 11; fg_on.epoch = 7; fg_on.sequence = 41;
      view.update(sunshine_streamline::frame_generation_query_status::observed, fg_on, true);
      render_settings settings;
      alpha_auto_policy session;
      const auto generic = session.decision();
      require(generic.state == alpha_auto_state::waiting_for_source && !generic.enabled,
        "Normalized UI fixture did not begin with an Auto session that detected nothing");
      ui_input::presentation observed{view.ui(), true};
      ui_input::frame input;
      input.status = ui_input::resolve(settings, observed);
      input.observation.session = &session;
      input.observation.now_ms = 1001;
      ui_plane_parameters plane;
      ui_adaptive::source scene;
      require(input.status.requested && input.status.fg_active() &&
        !input.for_render(plane, scene).available(),
        "Auto Off stopped dedicated input discovery or missing FG input became usable");
      // Even a stale view or an incorrect current-color hint cannot bypass the
      // presentation adapter's requirement for a usable submitted real input.
      input.kind = ui_input_kind::current_color_alpha;
      input.view = {123};
      require(!input.for_render(plane, scene).available(),
        "Missing FG input silently selected generated current color");
      input.automatic_detection = true;
      input.detection.current_color = true; // A stale candidate set is guarded too.
      require(!input.for_render(plane, scene).available() && !input.detection.current_color,
        "Automatic discovery admitted generated current color at the normalized boundary");
      input.detection.current_color = true;
      input.detection.masks[1] = {456};
      const auto captured_candidates = input.for_render(plane, scene);
      require(captured_candidates.available() && captured_candidates.kind == ui_input_kind::unavailable &&
        captured_candidates.detection && !captured_candidates.detection->current_color &&
        captured_candidates.detection->masks[1].handle == 456,
        "FG current-color filtering discarded an independent captured candidate");
      input.automatic_detection = false;
      input.detection = {};
      view.update(sunshine_streamline::frame_generation_query_status::unavailable, {}, true);
      const auto held = ui_input::resolve(settings, {view.ui(), true});
      require(held.fg_active() && held.fg.epoch == 7 && !held.effective(),
        "Missing observer data cleared the provider's confirmed FG requirement");

      input.status.retained_alpha_ready = true;
      input.observation.retained = true;
      input.kind = ui_input_kind::captured_color_alpha;
      auto render_input = input.for_render(plane, scene);
      require(render_input.available() && render_input.kind == ui_input_kind::captured_color_alpha &&
        render_input.automatic == &input.observation && render_input.automatic->session == &session,
        "Generic real-input alpha lost its shared automatic policy or acquired dedicated semantics");
      input.kind = ui_input_kind::dedicated_mask;
      input.channel = ui_mask_channel::red;
      render_input = input.for_render(plane, scene);
      require(render_input.available() && render_input.kind == ui_input_kind::dedicated_mask &&
        render_input.channel == ui_mask_channel::red && render_input.view.handle == 123 &&
        session.decision().state == alpha_auto_state::waiting_for_source,
        "Dedicated input was blocked by an undetected Auto session or changed its mode");
      input.view = {};
      require(!input.for_render(plane, scene).available(),
        "Failed captured-mask materialization fell back to current color");
      input.view = {123};
      settings.ui_protection = source_alpha_mode::off;
      input.status = ui_input::resolve(settings, observed);
      input.status.retained_alpha_ready = true;
      require(!input.for_render(plane, scene).available(),
        "A retained dedicated mask bypassed Manual Off at the normalized boundary");

      settings.ui_protection = source_alpha_mode::automatic;
      observed.mode.enabled = false;
      ++observed.mode.sequence;
      input.status = ui_input::resolve(settings, observed);
      input.kind = ui_input_kind::current_color_alpha;
      input.view = {};
      input.observation.retained = false;
      input.channel = ui_mask_channel::alpha;
      require(input.for_render(plane, scene).available() && !input.status.fg_active(),
        "Confirmed FG Off did not restore eligible current-color alpha");
      renderer unconfigured;
      input.complete(unconfigured, false);
      require(!input.status.rendered && !input.status.applied &&
        input.status.coverage.state == alpha_auto_state::waiting_for_source,
        "Failed rendering published an applied input or changed the shared Auto decision");
    }

    static void normalized_ui_scene_match_only_gates_adaptive_evidence() {
      using namespace sunshine_game3d;
      ui_input::frame input;
      input.status.requested = input.status.retained_alpha_ready = true;
      input.status.fg = {true, true, false, 1, 11, 7, 41};
      input.kind = ui_input_kind::dedicated_mask;
      input.view = {123};
      input.observation.retained = true;
      input.observation.now_ms = 1200; input.observation.tick_ms = 1100;
      input.observation.epoch = 7; input.observation.revision = 3;
      input.observation.viewport = 11; input.observation.sequence = 101;
      ui_adaptive::source scene;
      scene.eligible = true; scene.epoch = 7; scene.revision = 3; scene.viewport = 11;
      scene.tick_ms = 1150; scene.sequence = 99; scene.source_id = 56;
      const auto matched = input.match_scene(scene, true);
      require(matched.eligible && matched.now_ms == 1200 && matched.tick_ms == 1100 &&
        matched.mask_sequence == 101 && matched.sequence == scene.sequence && matched.source_id == scene.source_id,
        "Matching retained UI did not preserve independent depth identity and conservative freshness");
      ui_plane_parameters plane;
      for (unsigned field = 0; field != 3; ++field) {
        auto unrelated = scene;
        if (field == 0) ++unrelated.epoch;
        if (field == 1) ++unrelated.revision;
        if (field == 2) ++unrelated.viewport;
        const auto rejected = input.match_scene(unrelated, true);
        require(!rejected.eligible && input.for_render(plane, rejected).available() &&
          input.for_render(plane, rejected).kind == ui_input_kind::dedicated_mask,
          "Depth/camera scope mismatch disabled an independently valid UI mask");
      }
      require(!input.match_scene(scene, false).eligible,
        "Unready scene admitted adaptive conflict evidence");
      scene.eligible = false;
      require(!input.match_scene(scene, true).eligible,
        "UI scope matching revived rejected depth evidence");
      input.observation.retained = false;
      scene.eligible = true; scene.epoch = 99;
      const auto current = input.match_scene(scene, true);
      require(current.eligible && current.tick_ms == scene.tick_ms && !current.mask_sequence,
        "Current-color alpha invented a retained-mask association or rejected unrelated provider metadata");
      // Manual On offers its candidates to detection (automatic_detection) but
      // keeps its explicit capture's provenance: the renderer applies that
      // capture directly where detection cannot run (over 3840, unprepared).
      ui_input::frame manual;
      manual.automatic_detection = true;
      manual.observation.now_ms = manual.observation.tick_ms = 1200;
      manual.observation.epoch = 7; manual.observation.revision = 4; manual.observation.viewport = 11;
      manual.observation.sequence = 500;
      scene.epoch = 7; scene.revision = 4; scene.viewport = 11; scene.tick_ms = 1150;
      const auto detected = manual.match_scene(scene, true);
      require(detected.eligible && detected.mask_sequence == 500 && detected.tick_ms == 1150,
        "An automatic detection was not matched as current-frame GPU output");
      manual.explicit_origin = manual.observation;
      manual.explicit_origin->retained = true;
      manual.explicit_origin->revision = 3; manual.explicit_origin->tick_ms = 1100; manual.explicit_origin->sequence = 101;
      const auto earlier = manual.match_scene(scene, true);
      require(!earlier.eligible && earlier.tick_ms == 1100 && earlier.mask_sequence == 101,
        "Manual On matched a capture of an earlier scene revision as current");
      manual.explicit_origin->revision = 4;
      require(manual.match_scene(scene, true).eligible, "Manual On rejected its capture of the current scene");
    }

    static void source_alpha_scope_lifetime() {
      publisher_t publisher;
      auto &proof = publisher.runtimes_[owner()];
      const sunshine_game3d::frame_generation_mode fg {true, true, false, 1, 0, 7, 41};
      proof.frame.source_alpha.requested = true;
      proof.frame.source_alpha.fg = fg;
      proof.frame.source_alpha.input_state = sunshine_game3d::source_alpha_input_state::state_conflict;
      proof.frame.depth_ready = true;
      proof.frame.diagnostics.frame_generation_active = false; // Ready Generic depth has no SL FG provenance.
      require(!proof.frame.source_alpha.effective(), "Generic depth bypassed the FG alpha guard");
      publish_source_alpha_ui(owner(), proof.frame.source_alpha);
      const auto visible = sunshine_game3d::query_source_alpha_ui(owner());
      require(visible.blocked_by_fg() && visible.fg.sequence == 41 &&
        visible.input_state == sunshine_game3d::source_alpha_input_state::state_conflict,
        "UI did not receive the renderer's frozen FG decision");
      auto presented = proof.frame.source_alpha;
      presented.mode = sunshine_game3d::source_alpha_mode::automatic;
      presented.input = sunshine_game3d::source_alpha_input::sl_ui_alpha;
      presented.rendered = presented.applied = presented.retained_alpha_ready = true;
      presented.automatic = presented.coverage.enabled = true;
      presented.coverage.state = sunshine_game3d::alpha_auto_state::automatic_on;
      publish_source_alpha_ui(owner(), presented);
      const auto active = sunshine_game3d::query_source_alpha_ui(owner());
      require(active.rendered && active.applied && active.input == sunshine_game3d::source_alpha_input::sl_ui_alpha &&
        active.coverage.state == sunshine_game3d::alpha_auto_state::automatic_on &&
        active.dedicated_ui_active(sunshine_game3d::source_alpha_mode::automatic, true),
        "UI did not receive the renderer's dedicated input and applied decision");
      publisher.invalidate(owner(), false);
      const auto invalidated = sunshine_game3d::query_source_alpha_ui(owner());
      require(!invalidated.rendered && !invalidated.applied &&
        invalidated.input == sunshine_game3d::source_alpha_input::none &&
        !invalidated.dedicated_ui_active(sunshine_game3d::source_alpha_mode::automatic, true),
        "An effects reload retained the prior applied UI source");
      // The confirmed game FG mode is the process's FG view's, not the
      // runtime's (fg_view::ui): an effects reload cannot clear it.
      sunshine_game3d::source_alpha_ui_decision retained;
      retained.requested = true;
      retained.fg = fg;
      require(retained.blocked_by_fg() && retained.fg.sequence == 41 &&
        retained.input_state == sunshine_game3d::source_alpha_input_state::not_observed &&
        !retained.rendered && !retained.applied && retained.input == sunshine_game3d::source_alpha_input::none,
        "An effects reload cleared a confirmed game FG mode");
      publish_source_alpha_ui(owner(), retained);
      require(!sunshine_game3d::query_source_alpha_ui(owner()).dedicated_ui_active(
        sunshine_game3d::source_alpha_mode::automatic, true),
        "FG mode continuity revived an unapplied dedicated UI source");
      publish_source_alpha_ui(owner(), presented);
      publisher.invalidate(owner(), true);
      const auto destroyed = sunshine_game3d::query_source_alpha_ui(owner());
      require(!destroyed.fg.known && !destroyed.rendered && !destroyed.applied &&
        destroyed.input == sunshine_game3d::source_alpha_input::none && publisher.runtimes_.empty(),
        "Runtime destruction retained FG mode or its UI status");
      // The exporter owns the unprotected run behind the overlay's warning: it
      // starts once, survives Presents that rendered nothing or still collect
      // their status sample, and ends on a protected rendered frame, a manual
      // mode or Game 3D off.
      auto unprotected = presented;
      unprotected.input = sunshine_game3d::source_alpha_input::automatic_mask;
      unprotected.coverage = {}; unprotected.coverage.state = sunshine_game3d::alpha_auto_state::automatic_off;
      unprotected.coverage.pixels = 1000; unprotected.qualification.available = true;
      auto &evidence = unprotected.coverage.evidence;
      // A V1-invalid offscreen UI layer (0x40) beside a full current alpha.
      evidence.candidates = 0x40 | 8;
      evidence.layer_invalid = 600;
      evidence.alpha_covered = {0, 0, 0, 1000}; evidence.alpha_invalid = {0, 0, 0, 0};
      unprotected.sdr_output = true;
      require(unprotected.unprotected(), "The fixture frame was protected");
      publish_source_alpha_ui(owner(), unprotected);
      const auto first = sunshine_game3d::query_source_alpha_ui(owner());
      require(first.unprotected_since_ms && first.sdr_output, "An unprotected frame did not start the run or lost its output mode");
      Sleep(20);
      publish_source_alpha_ui(owner(), unprotected);
      auto skipped = unprotected; skipped.rendered = skipped.applied = false;
      publish_source_alpha_ui(owner(), skipped);
      auto collecting = unprotected; collecting.coverage = {};
      collecting.coverage.state = sunshine_game3d::alpha_auto_state::collecting;
      publish_source_alpha_ui(owner(), collecting);
      publish_source_alpha_ui(owner(), unprotected);
      require(sunshine_game3d::query_source_alpha_ui(owner()).unprotected_since_ms == first.unprotected_since_ms,
        "Unprotected, unrendered or collecting Presents restarted the run");
      publish_source_alpha_ui(owner(), skipped, false);
      require(!sunshine_game3d::query_source_alpha_ui(owner()).unprotected_since_ms, "Game 3D off kept the run");
      publish_source_alpha_ui(owner(), presented);
      require(!sunshine_game3d::query_source_alpha_ui(owner()).unprotected_since_ms, "A protected rendered frame kept the run");
      publish_source_alpha_ui(owner(), unprotected);
      auto manual = skipped; manual.mode = sunshine_game3d::source_alpha_mode::on;
      publish_source_alpha_ui(owner(), manual);
      require(!sunshine_game3d::query_source_alpha_ui(owner()).unprotected_since_ms, "A manual mode kept the run");
      clear_automatic_ui(owner());
    }

    static void ui_source_choice_and_runtime_lifetime() {
      namespace ui = sunshine_game3d::ui_input;
      using choice = sunshine_game3d::ui_qualification::choice;
      runtime_fixture::empty_runtime runtime;
      ui::invalidate(&runtime);
      // Selecting before a GPU frame must work without touching the device or
      // manufacturing available pixels or requiring human approval.
      ui::select_source(&runtime, choice::sl_backbuffer);
      const auto selected = ui::source_status(&runtime);
      require(selected.selected == choice::sl_backbuffer && selected.token && !selected.available,
        "Pre-frame source selection disappeared or manufactured captured pixels");
      ui::suspend(&runtime);
      const auto suspended = ui::source_status(&runtime);
      require(suspended.selected == choice::sl_backbuffer && suspended.token > selected.token &&
        !suspended.available, "Disabling Game 3D lost the source choice or kept stale pixels");
      ui::suspend(&runtime);
      require(ui::source_status(&runtime).token == suspended.token,
        "Repeated disabled presentations continually restarted source identity");
      ui::select_source(&runtime, choice::sl_hudless);
      require(ui::source_status(&runtime).selected == choice::sl_hudless,
        "Source choice could not be changed while Game 3D was disabled");
      ui::invalidate(&runtime);
      require(ui::source_status(&runtime).selected == choice::automatic && !ui::source_status(&runtime).available,
        "Destroyed runtime retained session choice or pixels");
      ui::select_source(&runtime, choice::sl_backbuffer);
      require(ui::source_status(&runtime).selected == choice::sl_backbuffer && !ui::source_status(&runtime).available,
        "Recreated runtime inherited pixels from its previous lifetime");
      ui::invalidate(&runtime);
    }

    static void disabled_native_reload_lifetime() {
      struct tracked_runtime : runtime_fixture::empty_runtime {
        std::uint64_t get_native() const override { return 0x123456; }
        void *get_hwnd() const override { return observed_foreground_window(); }
      } runtime;
      struct tracked_swapchain : api::swapchain {
        std::uint64_t get_native() const override { return 0x123456; }
#define UNEXPECTED_SWAPCHAIN_CALL(...) __VA_ARGS__ override { throw std::runtime_error("Disabled Present accessed swapchain GPU state: " #__VA_ARGS__); }
        UNEXPECTED_SWAPCHAIN_CALL(void get_private_data(const std::uint8_t[16], std::uint64_t *) const)
        UNEXPECTED_SWAPCHAIN_CALL(void set_private_data(const std::uint8_t[16], std::uint64_t))
        UNEXPECTED_SWAPCHAIN_CALL(api::device *get_device())
        UNEXPECTED_SWAPCHAIN_CALL(void *get_hwnd() const)
        UNEXPECTED_SWAPCHAIN_CALL(api::resource get_back_buffer(std::uint32_t))
        UNEXPECTED_SWAPCHAIN_CALL(std::uint32_t get_back_buffer_count() const)
        UNEXPECTED_SWAPCHAIN_CALL(std::uint32_t get_current_back_buffer_index() const)
        UNEXPECTED_SWAPCHAIN_CALL(bool check_color_space_support(api::color_space) const)
        UNEXPECTED_SWAPCHAIN_CALL(api::color_space get_color_space() const)
#undef UNEXPECTED_SWAPCHAIN_CALL
      } swapchain;
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      publisher.track_runtime(&runtime);
      auto &proof = publisher.runtimes_.at(&runtime);
      proof.renderer = std::make_unique<sunshine_game3d::renderer>();
      const auto *renderer = proof.renderer.get();
      // Exercise the real disabled Present branch. Controls are uninitialized
      // in this isolated fixture, so it must not touch a device or GPU queue.
      publisher.render_present(&swapchain);
      require(!publisher.native_enabled(&runtime), "Disabled native path was reported enabled");
      require(publisher.ring_.own_stereo() == wire::own_stereo_e::off, "A Present with Game 3D off did not tell the host so");
      publisher.invalidate(&runtime, false);
      auto &reloaded = publisher.runtimes_.at(&runtime);
      require(reloaded.swapchain == runtime.get_native() && reloaded.renderer.get() == renderer,
        "Disabled reload lost the swapchain mapping or native renderer needed for re-enable");
      require(!reloaded.addon_native && reloaded.output_format == api::format::unknown && !reloaded.frame.prepared,
        "Disabled reload retained stale native frame state");
      // Mirror the next enabled Present after lookup, without configuring GPU
      // objects. A real no-FX runtime fixture separately exercises rendering.
      const auto found = std::find_if(publisher.runtimes_.begin(), publisher.runtimes_.end(),
        [&](const auto &entry) { return entry.second.swapchain == runtime.get_native(); });
      require(found != publisher.runtimes_.end() && found->first == &runtime,
        "Re-enable could no longer locate the runtime from its swapchain");
      found->second.addon_native = true;
      require(publisher.native_enabled(&runtime), "Re-enabled native owner was not retained");
      publisher.invalidate(&runtime, false);
      require(publisher.runtimes_.at(&runtime).renderer.get() == renderer,
        "Re-enabled reload replaced the native owner");
      publisher.invalidate(&runtime, true, runtime.get_native());
      require(publisher.runtimes_.empty() && !publisher.native_enabled(&runtime),
        "Runtime destruction retained a disabled/re-enabled native owner");
    }

    static void native_effects_reload_keeps_owner() {
      using phase = sunshine_game3d::automatic_phase;
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      activate(publisher);
      auto &proof = publisher.runtimes_.at(owner());
      proof.addon_native = true;
      proof.swapchain = 99;
      proof.renderer = std::make_unique<sunshine_game3d::renderer>();
      const auto *renderer = proof.renderer.get();
      proof.output_format = api::format::r10g10b10a2_unorm;
      proof.frame.prepared = proof.frame.depth_ready = true;
      proof.frame.scene.ready = true;
      proof.frame.scene.scale = 4.f;
      proof.frame.scene_source = {1, 2, 3, 4};
      proof.raw_basis_epoch = 77;
      publish_automatic_ui(owner(), {phase::ready, true});
      publisher.set_overlay_open(owner(), true);
      const auto before_reload = publisher.ring_.shared_->metadata_sequence;
      publisher.invalidate(owner(), false);
      const auto &reloaded = publisher.runtimes_.at(owner());
      require(reloaded.addon_native && reloaded.swapchain == 99 && reloaded.renderer.get() == renderer &&
          reloaded.output_format == api::format::r10g10b10a2_unorm && reloaded.rendered_since_present,
        "Native effects reload invalidated its runtime, renderer or published output");
      require(reloaded.frame.prepared && reloaded.frame.depth_ready &&
          reloaded.frame.scene.ready && reloaded.frame.scene.scale == 4.f &&
          reloaded.frame.scene_source == std::array<std::uint64_t, 4>{1, 2, 3, 4} &&
          reloaded.raw_basis_epoch == 77,
        "Native effects reload discarded a matching depth frame or scene calibration");
      require(publisher.ring_.shared_->metadata_sequence == before_reload && publisher.ring_.shared_->metadata.generation == 1 &&
          publisher.ring_.published_runtime_ == owner() && publisher.overlay_open(owner()) &&
          sunshine_game3d::query_automatic(owner()).phase == phase::ready,
        "Native effects reload churned active metadata, overlay or automatic status");
      publisher.invalidate(owner(), true, 99);
      require(publisher.runtimes_.empty() && !publisher.ring_.published_runtime_ &&
          !publisher.ring_.shared_->metadata.generation && !publisher.overlay_open(owner()) &&
          sunshine_game3d::query_automatic(owner()).phase == phase::unavailable,
        "Native runtime destruction retained output, owner or automatic status");
    }

    // destroy_effect_runtime also precedes every ResizeBuffers: the ring goes
    // with its runtime, once its recorded work was fenced.
    static void runtime_reset_releases_ring() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      activate(publisher);
      publisher.ring_.generation_ = std::make_unique<generation_t>();
      publisher.ring_.generation_->runtime = publisher.ring_.generation_->owner_runtime = owner();
      publisher.invalidate(owner(), true, 99);
      require(!publisher.ring_.generation_ && !publisher.ring_.retired_, "A runtime reset kept its finished ring");
      activate(publisher);
      publisher.ring_.generation_ = pending_generation();
      publisher.invalidate(owner(), true, 99);
      require(!publisher.ring_.generation_ && publisher.ring_.retired_, "A runtime reset released a ring with an unfenced recording");
      publisher.swapchain_destroyed(99);
      publisher.ring_.release_idle_rings(publisher_t::export_views{publisher});
      require(publisher.ring_.retired_ != nullptr, "A retired ring was released before its work was fenced");
      // No GPU commands exist in this test; mark the synthetic copy discarded.
      publisher.ring_.retired_->pending_slot = wire::slot_count;
      publisher.ring_.retired_->last_submitted = 0;
      publisher.ring_.release_idle_rings(publisher_t::export_views{publisher});
      require(!publisher.ring_.retired_, "The next Present kept a retired ring whose work finished");
      std::puts("PASS a runtime reset releases its export ring behind the ring's fence");
    }

    // A timing line carries its window's length, so a runtime reset's early,
    // shorter last window (and the UI layer copies it counted) is logged; the
    // UI layer group ends with its longest skip gap; the next window starts
    // at the line.
    static void timing_window_length() {
      publisher_t publisher;
      auto &proof = publisher.runtimes_[owner()];
      proof.timing.presents = 4;
      proof.timing.cpu_sum_ms = 0.8;
      proof.timing.cpu_max_ms = 0.5;
      proof.timing.start = 1000;
      proof.timing.next_log = 11000;
      char message[1024]{};
      publisher.close_timing_window(proof, 3500, message);
      const std::string line = message;
      const std::string tail = " window_ms=2500";
      require(line.rfind("Sunshine Game 3D timing: presents=4 cpu_ms={mean=0.200 max=0.500}", 0) == 0 &&
          line.find(" ui_layer={copies=") != std::string::npos &&
          line.find(" skip_gap_ms=0.0 targets_dropped=0 refused=0 refused_by={simultaneous=0 enhanced=0 not_render_target=0 "
                    "no_state=0 unobserved=0 discarded=0 latched=0 interop=0 unproven=0 other=0} copies_enhanced=0 copies_promoted=0}" + tail) != std::string::npos &&
          line.size() > tail.size() &&
          line.compare(line.size() - tail.size(), tail.size(), tail) == 0,
        "The timing line did not end with its window's length after the UI layer group, its skip gap, dropped targets, "
        "refused clear-boundary copies by reason, enhanced copies and promoted copies");
      require(!proof.timing.presents && proof.timing.start == 3500 && proof.timing.next_log == 13500,
        "Closing a timing window did not start the next one at its line");
      // An empty window (a line right after the previous one) logs zero means.
      publisher.close_timing_window(proof, 3500, message);
      require(std::strstr(message, "presents=0 cpu_ms={mean=0.000 max=0.000}") &&
          std::strstr(message, " window_ms=0"), "An empty timing window was not logged as empty");
      std::puts("PASS timing line: window length, early last window, UI layer skip gap");
    }

    // A gap of 100 ms or more between a runtime's Presents is logged (E33 10-22 froze 229 and 341 ms while the
    // host's picture waited on the GPU); a slower stretch, a loading screen below 10 fps, logs at most 10 lines
    // per 10 s and counts the rest on the next line it logs. fg is the state before the gap.
    static void present_gap_measurement() {
      publisher_t publisher;
      auto &proof = publisher.runtimes_[owner()];
      LARGE_INTEGER frequency {};
      QueryPerformanceFrequency(&frequency);
      const auto at_ms = [&](double ms) { return static_cast<std::int64_t>(ms * double(frequency.QuadPart) / 1000.0); };
      const auto first = publisher.measure_present_gap(proof, at_ms(1000), 1000);
      require(!first.log && first.ms == 0, "The first Present measured a gap");
      require(!publisher.measure_present_gap(proof, at_ms(1099), 1099).log, "A 99 ms frame was logged as a gap");
      proof.frame.diagnostics.frame_generation_active = true;
      const auto freeze = publisher.measure_present_gap(proof, at_ms(1440), 1440);
      require(freeze.log && freeze.fg && freeze.ms > 340.5 && freeze.ms < 341.5 && !freeze.suppressed,
        "A 341 ms freeze was not logged with its length and the FG state before it");
      double at = 1440;
      for (unsigned i = 0; i != 11; ++i) {
        at += 150;
        const auto gap = publisher.measure_present_gap(proof, at_ms(at), std::uint64_t(at));
        require(gap.log == (i < 9), "A slow stretch logged more than 10 gaps in a window");
      }
      at = 11440 + 150;
      const auto next = publisher.measure_present_gap(proof, at_ms(at), std::uint64_t(at));
      require(next.log && next.suppressed == 2, "The next window's first gap did not count the gaps left unlogged");
      std::puts("PASS present gaps: 100 ms threshold, FG state before the gap, 10 lines per 10 s");
    }

    static void color_contract() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      activate(publisher);
      runtime_t proof;
      proof.color = {api::color_space::hdr10_pq, wire::transfer::scrgb};
      require(publisher.source_color_matches(owner(), proof, api::color_space::hdr10_pq), "matching PQ source rejected");
      require(!publisher.source_color_matches(owner(), proof, api::color_space::scrgb), "stale PQ decoder accepted a scRGB source");
      require(!publisher.ring_.shared_->metadata.generation, "changed game transfer retained stale HDR publication");
      proof.color = {api::color_space::srgb, wire::transfer::srgb};
      require(publisher.source_color_matches(owner(), proof, api::color_space::srgb), "SDR game requires an SDR desktop");

      wire::metadata_t metadata;
      source_t source;
      source.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      source.color = proof.color;
      export_ring::set_source(metadata, source);
      require(metadata.color_transfer == wire::transfer::srgb, "floating point format incorrectly implied HDR");
      source.color = {api::color_space::scrgb, wire::transfer::scrgb};
      export_ring::set_source(metadata, source);
      require(metadata.color_transfer == wire::transfer::scrgb && metadata.dxgi_format == 10, "explicit scRGB metadata lost its transfer");
      require(metadata.protocol_version == wire::version, "an FP16 export left this protocol");
      // The 10-bit PQ export (docs/reshade-sbs.md, PQ wire transfer): the same protocol, R10G10B10A2 only.
      source.color = {api::color_space::hdr10_pq, wire::transfer::pq};
      source.format = DXGI_FORMAT_R10G10B10A2_UNORM;
      export_ring::set_source(metadata, source);
      require(metadata.color_transfer == wire::transfer::pq && metadata.dxgi_format == 24 &&
          metadata.protocol_version == wire::version, "a PQ export is not R10G10B10A2 PQ of this protocol");
      require(wire::supported_format(metadata.dxgi_format, metadata.color_transfer) &&
          !wire::supported_format(10, wire::transfer::pq), "the PQ transfer accepted FP16");
      // Capabilities and the declared protocol count only for the nonce they
      // answer; a replaced consumer's declaration grants nothing.
      auto &shared = *publisher.ring_.shared_;
      shared.consumer_capabilities = wire::consumer_accepts_pq;
      shared.consumer_protocol = wire::version;
      shared.capability_nonce = 41;
      require(read_capabilities(shared, 41) == wire::consumer_accepts_pq, "the answered consumer's PQ capability was lost");
      require(read_consumer_protocol(shared, 41) == wire::version, "the answered consumer's protocol was lost");
      require(!read_capabilities(shared, 42) && !read_capabilities(shared, 0), "a stale capability nonce granted PQ");
      require(!read_consumer_protocol(shared, 42) && !read_consumer_protocol(shared, 0), "a stale capability nonce declared a protocol");
      shared.capability_nonce = 0;
      require(!read_capabilities(shared, 41) && !read_consumer_protocol(shared, 41), "an undeclared consumer granted PQ or a protocol");
      shared.consumer_capabilities = 0;
      shared.consumer_protocol = 0;
      // A consumer's strength scales the game's own only for the nonce it was
      // written for, and only inside its range; everything else leaves the
      // game's strength alone.
      require(read_strength_scale(shared, 41) == 1.f, "a consumer that asked for no strength changed the game's");
      shared.strength_nonce = 41;
      shared.consumer_strength_milli = 3500;
      require(read_strength_scale(shared, 41) == 2.f, "the answered consumer's strength was not applied");
      require(read_strength_scale(shared, 42) == 1.f && read_strength_scale(shared, 0) == 1.f,
        "a replaced or absent consumer's strength was applied");
      shared.consumer_strength_milli = 1;
      require(read_strength_scale(shared, 41) == 0.f, "the smallest strength was not flat");
      shared.consumer_strength_milli = 2;
      require(read_strength_scale(shared, 41) == 2.f / 1750.f, "a strength just above flat was not applied");
      shared.consumer_strength_milli = 4800;
      require(read_strength_scale(shared, 41) == 4800.f / 1750.f, "the highest strength was not applied");
      shared.consumer_strength_milli = 1750;
      require(read_strength_scale(shared, 41) == 1.f, "the neutral strength changed the game's");
      for (const std::uint32_t outside : {0u, 4801u, 175000u, 0xffffffffu}) {
        shared.consumer_strength_milli = outside;
        require(read_strength_scale(shared, 41) == 1.f, "a strength outside the range was applied");
      }
      require(wire::strength_as_milli(1.75f) == 1750 && wire::strength_as_milli(.001f) == 1 &&
          wire::strength_as_milli(4.8f) == 4800 && wire::strength_as_milli(1.55f) == 1550 &&
          wire::strength_as_milli(4.81f) == 0 &&
          wire::strength_as_milli(0.f) == 0 && wire::strength_as_milli(std::numeric_limits<float>::quiet_NaN()) == 0,
        "a strength was written as another value");
      shared.strength_nonce = 0;
      shared.consumer_strength_milli = 0;
      // The export transfer per source and capabilities: an HDR10 source
      // always packs PQ (every consumer accepts it), native scRGB
      // only for a consumer that encodes HDR10 PQ (consumer_stream_pq).
      using cs = api::color_space;
      const auto both = wire::consumer_accepts_pq | wire::consumer_stream_pq;
      require(exports_pq(cs::hdr10_pq, wire::consumer_accepts_pq) && exports_pq(cs::hdr10_pq, both) &&
          exports_pq(cs::hdr10_pq, 0),
        "an HDR10 source chose the wrong export transfer");
      require(!exports_pq(cs::scrgb, wire::consumer_accepts_pq) && exports_pq(cs::scrgb, wire::consumer_stream_pq) &&
          exports_pq(cs::scrgb, both) && !exports_pq(cs::scrgb, 0),
        "a native scRGB source packed PQ without an HDR10 stream, or FP16 for one");
      require(!exports_pq(cs::srgb, both) && !exports_pq(cs::unknown, both), "an SDR source packed PQ");
      // C3: a native render is exported only to a consumer whose transfer
      // answer matches the one it rendered for. An HDR10 render is PQ for
      // every consumer, so a host that attaches between it and its export
      // takes it. A native scRGB render made for an SDR stream (FP16) is not
      // exported to an HDR stream that takes PQ, which gets the next
      // Present's PQ render instead; the reverse holds too.
      require(transfer_current(true, exports_pq(cs::hdr10_pq, wire::consumer_accepts_pq)) &&
          transfer_current(exports_pq(cs::hdr10_pq, 0), exports_pq(cs::hdr10_pq, both)),
        "an HDR10 render made before its consumer attached was refused");
      require(!transfer_current(false, exports_pq(cs::scrgb, both)),
        "an FP16 render made before a PQ stream attached was exported to it");
      require(!transfer_current(true, exports_pq(cs::scrgb, wire::consumer_accepts_pq)),
        "a PQ render was exported to a consumer without an HDR10 stream");
      // A requested PQ render that fell back to FP16 (no PQ pack, or its
      // texture failed) still exports FP16 to that consumer: only the request
      // is compared, not the transfer the render ended with.
      require(transfer_current(true, true) && transfer_current(false, false) &&
          transfer_current(false, exports_pq(cs::srgb, both)),
        "a render was refused for the consumer it was made for");
    }

    // Each export pause is logged with its class (export_pause_class): the
    // routine reasons are the host's, the game's or the player's; every other
    // reason, a new one included, is a fault the readiness report warns on.
    static void export_pause_classes() {
      for (const auto reason : routine_export_pauses)
        require(std::strcmp(export_pause_class(reason), "routine") == 0, "a routine export pause was classed a fault");
      // A toggle or resize builds the renderer again in the background; only one that cannot be built is a fault.
      require(std::strcmp(export_pause_class("renderer_preparing"), "routine") == 0, "a renderer still being prepared was classed a fault");
      for (const char *reason : {"device_removed", "ring_creation_failed", "fence_signal_failed", "renderer_unavailable",
             "consumer_protocol", "consumer_undeclared", "output_unavailable", "generation_limit", "a_future_reason"})
        require(std::strcmp(export_pause_class(reason), "fault") == 0, "a faulting export pause was classed routine");
      // A child swapchain window's focus loss, hiding or resizing is as routine as a top-level
      // window's not_foreground pause (info); the other verdicts and "ambiguous" warn.
      namespace owner = reshade_bridge::window_owner;
      for (const auto verdict : {owner::verdict::owner, owner::verdict::not_foreground, owner::verdict::not_visible,
             owner::verdict::partial})
        require(routine_window_verdict(owner::verdict_name(verdict)), "a routine child window verdict is logged as a warning");
      for (const auto verdict : {owner::verdict::overlapped, owner::verdict::other_process, owner::verdict::incomplete,
             owner::verdict::not_child})
        require(!routine_window_verdict(owner::verdict_name(verdict)), "a refused child window verdict is logged at info");
      require(!routine_window_verdict("ambiguous") && !routine_window_verdict("a_future_verdict"),
        "an ambiguous or unknown window verdict is logged at info");
      std::puts("PASS export pause class: the routine pauses are named, every other reason is a fault; routine child window verdicts are info");
    }

    // Only a host that declared this export protocol is answered
    // (consumer_speaks_protocol): another release's is refused by name, once
    // per request, and gets no ring; neither does an undeclared request.
    static void consumer_protocol_refusal() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      activate(publisher);
      auto &shared = *publisher.ring_.shared_;
      const auto request = [&](std::uint64_t nonce, std::uint32_t protocol) {
        shared.consumer_protocol = protocol;
        shared.capability_nonce = nonce;
        shared.consumer_nonce = nonce;
      };
      request(7, wire::version - 1);
      require(!publisher.ring_.consumer_speaks_protocol(owner(), 7) && publisher.ring_.refused_nonce_ == 7, "a host of another protocol was answered or not named");
      require(!publisher.ring_.shared_->metadata.generation, "a refused host kept the published generation");
      require(!publisher.ring_.consumer_speaks_protocol(owner(), 7) && publisher.ring_.refused_nonce_ == 7, "a refused host was answered on its next Present");
      request(8, 0);
      require(!publisher.ring_.consumer_speaks_protocol(owner(), 8) && publisher.ring_.refused_nonce_ == 7, "an undeclared request was answered or named");
      request(9, wire::version);
      require(publisher.ring_.consumer_speaks_protocol(owner(), 9), "a host of this protocol was refused");
      require(!publisher.ring_.consumer_speaks_protocol(owner(), 10), "another request's declaration was answered");
      std::puts("PASS export protocol: only a host declaring this protocol is answered; another is refused by name, once per request");
    }

    // What the host is told about the game's own 3D: by phase and settings, only by the runtime in
    // front, and from the start again for each publisher.
    static void own_stereo_word() {
      using word = wire::own_stereo_e;
      using phase = sunshine_game3d::automatic_phase;
      const sunshine_game3d::render_settings on;
      std::array<sunshine_game3d::render_settings, 4> no_3d_wanted;
      no_3d_wanted[0].enabled = false;
      no_3d_wanted[1].strength = 0.f;
      no_3d_wanted[2].strength = std::numeric_limits<float>::quiet_NaN();
      no_3d_wanted[3].depth_view = 1;
      for (int value = 0; value <= int(phase::odd_size); ++value) {
        const auto current = phase(value);
        const auto flat = current == phase::unsupported_api ? word::no_picture : current == phase::unsupported_resolution ? word::too_large : word::no_3d;
        require(own_stereo_of(on, current, false) == flat, "a phase without 3D told another word");
        require(own_stereo_of(on, current, true) == (flat == word::no_3d ? word::shown : flat),
          "full strength was not told as shown, or was told for a picture that is not rendered");
        for (const auto &settings : no_3d_wanted)
          require(own_stereo_of(settings, current, true) == word::off && own_stereo_of(settings, current, false) == word::off,
            "a game whose panel asks for no 3D told another word");
      }

      struct window_runtime : runtime_fixture::empty_runtime {
        void *get_hwnd() const override { return GetDesktopWindow(); }
      } runtime;
      runtime_t proof;
      for (const std::uint64_t tick : {0, 250, 500}) proof.raw_reentry.update(true, tick);
      auto publisher = std::make_unique<publisher_t>();
      require(publisher->init(), "mapping creation failed");
      require(publisher->ring_.own_stereo() == word::no_picture, "a new mapping did not say that the add-on has seen no picture");
      const auto tell = [&](const sunshine_game3d::render_settings &settings, HWND foreground) {
        const HWND before = test_foreground_window.exchange(foreground, std::memory_order_acq_rel);
        std::lock_guard<std::mutex> lock(publisher->mutex_);
        publisher->tell_own_stereo(&runtime, proof, settings);
        test_foreground_window.store(before, std::memory_order_release);
        return publisher->ring_.own_stereo();
      };
      require(tell(on, GetDesktopWindow()) == word::shown, "the runtime in front did not tell its word");
      publisher->ring_.publish(publisher->ring_.identity_);
      require(tell(no_3d_wanted[0], nullptr) == word::shown, "a game out of focus changed its word");
      require(tell(no_3d_wanted[0], GetDesktopWindow()) == word::off, "the runtime in front did not tell its next word");

      // An attached host keeps the mapping when the device is lost.
      const auto name = std::wstring(wire::mapping_prefix) + std::to_wstring(GetCurrentProcessId());
      const HANDLE mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
      auto *host = static_cast<wire::shared_state_t *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(wire::shared_state_t)));
      require(host != nullptr, "cannot open the export mapping");
      publisher.reset();
      require(host->own_stereo == std::uint32_t(word::no_picture), "an unloaded publisher left its last word to the host");
      host->own_stereo = std::uint32_t(word::shown);
      publisher = std::make_unique<publisher_t>();
      require(publisher->init() && publisher->ring_.own_stereo() == word::no_picture, "a kept mapping did not start again");
      publisher.reset();
      UnmapViewOfFile(host);
      CloseHandle(mapping);
      std::puts("PASS own 3D: the word for the host follows the phase, the settings and the runtime in front");
    }

    static void bounded_retirement() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      publisher.ring_.generation_ = pending_generation();
      require(!publisher.ring_.generation_->finished(), "unsubmitted copy appeared complete");
      publisher.ring_.generation_->owner_destroyed = true;
      publisher.ring_.retire_destroyed_generation(publisher_t::export_views{publisher});
      require(!publisher.ring_.generation_ && publisher.ring_.retired_, "destroyed runtime blocked its successor");
      publisher.ring_.generation_ = pending_generation();
      publisher.ring_.generation_->owner_destroyed = true;
      publisher.ring_.retire_destroyed_generation(publisher_t::export_views{publisher});
      require(publisher.ring_.generation_ && publisher.ring_.retired_ && publisher.ring_.retirement_limit_logged_, "unconfirmed generations were not bounded");
      // No GPU commands exist in this test; mark those synthetic copies discarded.
      publisher.ring_.generation_->pending_slot = publisher.ring_.retired_->pending_slot = wire::slot_count;
      publisher.ring_.generation_->last_submitted = publisher.ring_.retired_->last_submitted = 0;
      publisher.ring_.retire_destroyed_generation(publisher_t::export_views{publisher});
      require(!publisher.ring_.generation_ && !publisher.ring_.retired_, "completed retired generations were not reclaimed");
    }

    static void d3d12_deferred_signal(bool retire_before_signal) {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      activate(publisher);
      auto generation = pending_generation();
      require(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(generation->device12.put()))), "D3D12 device creation failed");
      D3D12_COMMAND_QUEUE_DESC queue_desc {};
      require(SUCCEEDED(generation->device12->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(generation->queue12.put()))), "D3D12 queue creation failed");
      require(SUCCEEDED(generation->device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(generation->fence12.put()))), "D3D12 shared fence creation failed");
      const auto native_queue = reinterpret_cast<std::uint64_t>(generation->queue12.get());
      publisher.ring_.generation_ = std::move(generation);
      InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&publisher.ring_.shared_->consumer_nonce), 42);
      publisher.ring_.generation_->pending_ui_parallax_uv = .0037f;
      store_state(publisher.ring_.shared_->slots[0], 1, wire::slot_state::writing);
      publisher.finish_present(native_queue + 1, 99);
      publisher.finish_present(native_queue, 100);
      require(publisher.ring_.generation_->pending_slot == 0, "unrelated queue/swapchain consumed a pending publication");
      require(publisher.ring_.shared_->slots[0].sequence == 0, "copy became visible before matching finish_present");
      if (retire_before_signal) {
        publisher.begin_present(99, api::color_space::srgb_nonlinear);
        require(!publisher.ring_.shared_->metadata.generation, "missing finish_present retained stale metadata");
        require(!publisher.ring_.generation_->finished(), "missing finish_present released pending resources");
      }
      publisher.finish_present(native_queue, 99);
      require(publisher.ring_.generation_->pending_slot == wire::slot_count, "matching Present did not fence the copy");
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      while (!publisher.ring_.generation_->finished() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      require(publisher.ring_.generation_->finished(), "native D3D12 publication fence did not complete");
      const auto &slot = publisher.ring_.shared_->slots[0];
      require(wire::control_state(slot.control) == (retire_before_signal ? wire::slot_state::writing : wire::slot_state::ready), "retired copy was republished or valid copy was hidden");
      if (!retire_before_signal) {
        require(slot.sequence == 1 && slot.qpc == 1234, "published copy lost its source timestamp");
        require(slot.cursor_plane_flags == wire::cursor_plane_present && slot.ui_parallax_uv == .0037f,
          "Published cursor plane did not follow its fenced source frame");
      }
    }

    // acquire_slot (docs/reshade-sbs.md, GPU handoff contract): free slots
    // first, then the oldest ready slot a newer completed frame supersedes;
    // the consumer's next frame and a still queued write are never reused.
    // CPU only: the slot words are set directly.
    static void slot_policy() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      publisher.ring_.generation_ = std::make_unique<generation_t>();
      auto &generation = *publisher.ring_.generation_;
      generation.id = 3;
      auto &slots = publisher.ring_.shared_->slots;
      const auto set = [&](std::array<std::pair<wire::slot_state, std::uint64_t>, wire::slot_count> states) {
        for (std::uint32_t i = 0; i != wire::slot_count; ++i) {
          store_state(slots[i], generation.id, states[i].first);
          slots[i].sequence = states[i].second;
        }
      };
      using s = wire::slot_state;
      bool overwrote = true;
      // The fourth word of most rows is the slot the consumer replaced, still
      // `reading` until its conversion's reads complete.
      set({{{s::ready, 5}, {s::free, 4}, {s::reading, 6}, {s::reading, 3}}});
      require(publisher.ring_.acquire_slot(6, &overwrote) == 1 && !overwrote, "a ready slot was taken over a free one");
      set({{{s::ready, 7}, {s::ready, 8}, {s::reading, 6}, {s::reading, 5}}});
      require(publisher.ring_.acquire_slot(8, &overwrote) == 0 && overwrote, "the oldest ready slot was not reused");
      require(wire::control_state(slots[1].control) == s::ready, "the newest unconsumed frame was claimed");
      set({{{s::reading, 6}, {s::ready, 8}, {s::reading, 7}, {s::reading, 5}}});
      require(publisher.ring_.acquire_slot(8) == wire::slot_count, "the ring's newest unconsumed frame was overwritten");
      set({{{s::reading, 9}, {s::ready, 8}, {s::reading, 7}, {s::reading, 6}}});
      require(publisher.ring_.acquire_slot(9) == 1, "a ready frame older than the consumer's was kept");
      // Writes 10 and 11 still queued (completed 9): 10 is the frame the
      // consumer claims next once its fence passes, so the Present is dropped
      // rather than written over it.
      set({{{s::reading, 9}, {s::ready, 10}, {s::ready, 11}, {s::reading, 8}}});
      require(publisher.ring_.acquire_slot(9) == wire::slot_count, "a queued write was reused");
      // 10 completed, 11 still queued: 10 is now the consumer's next frame. A
      // consumer that comes before 11 completes must still find it.
      require(publisher.ring_.acquire_slot(10) == wire::slot_count, "the consumer's next frame was written over");
      require(publisher.ring_.acquire_slot(11, &overwrote) == 1 && overwrote, "a completed ready frame a newer completed one supersedes was kept");
      // A free slot whose write is still queued is never reused either.
      set({{{s::reading, 9}, {s::free, 12}, {s::ready, 11}, {s::reading, 8}}});
      require(publisher.ring_.acquire_slot(9) == wire::slot_count, "a free slot's queued write was reused");
      // The live FG-on ring (Stellar Blade 10-06): the consumer holds 6, the
      // slot it replaced (5) is still being read, and 7, its next frame, is
      // ready. Three slots had none left for this Present; the fourth takes it.
      set({{{s::reading, 5}, {s::reading, 6}, {s::ready, 7}, {s::free, 4}}});
      require(publisher.ring_.acquire_slot(7, &overwrote) == 3 && !overwrote, "the fourth slot did not take the Present three slots dropped");
      // ...and while that write (8) is still queued, the next Present waits for
      // the replaced slot's reads rather than writing over 7 or 8.
      set({{{s::reading, 5}, {s::reading, 6}, {s::ready, 7}, {s::ready, 8}}});
      require(publisher.ring_.acquire_slot(7) == wire::slot_count, "the consumer's next frame or a queued write was reused");
      set({{{s::free, 5}, {s::reading, 6}, {s::ready, 7}, {s::ready, 8}}});
      require(publisher.ring_.acquire_slot(7, &overwrote) == 0 && !overwrote, "a returned slot was not reused");
      // Another generation's words are never claimed.
      set({{{s::free, 0}, {s::free, 0}, {s::free, 0}, {s::free, 0}}});
      for (auto &slot : slots) store_state(slot, generation.id + 1, s::free);
      require(publisher.ring_.acquire_slot(0) == wire::slot_count, "another generation's slot was claimed");
      std::puts("PASS export slot policy: free first, oldest superseded ready, the consumer's next frame kept, no queued write reused, a fourth slot beside held, retiring and next frames");
    }

    static void consumer_silence() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      auto &ring = publisher.ring_;
      ring.generation_ = std::make_unique<generation_t>();
      auto &generation = *ring.generation_;
      auto &slots = ring.shared_->slots;
      using s = wire::slot_state;
      const auto reset = [&] {
        auto metadata = ring.identity_;
        metadata.generation = ++generation.id;
        ring.publish(metadata, true);
        // Keep one slot in circulation. A newer held frame permits overwriting it.
        for (unsigned i = 1; i < wire::slot_count; ++i) {
          slots[i].sequence = 100;
          store_state(slots[i], generation.id, s::reading);
        }
      };
      const auto acquire = [&](std::uint64_t ms, bool expect_overwrite = false) {
        bool overwrote = false;
        const auto index = ring.acquire_slot(100, &overwrote);
        require(index == 0 && overwrote == expect_overwrite, "unexpected export slot claim");
        return ring.consumer_silent(index, overwrote, ms);
      };
      const auto publish = [&] {
        ++generation.last_submitted;
        ring.complete_slot(0, 1, [](auto...) {});
      };
      const auto abandon = [&] {
        slots[0].sequence = ++generation.last_submitted;
        require(exchange_state(slots[0], generation.id, s::free, s::writing), "unpublished slot did not return");
      };

      reset();
      require(!acquire(0), "new generation was already silent");
      publish();
      require(!acquire(1000, true), "early timeout on overwrite");
      for (unsigned ms = 2000; ms <= 5000; ms += 1000) {
        abandon();
        require(acquire(ms) == (ms == 5000), "producer recycling changed the consumer timeout");
      }
      publish();
      require(exchange_state(slots[0], generation.id, s::reading, s::ready) &&
          exchange_state(slots[0], generation.id, s::free, s::reading), "consumer did not return its frame");
      require(!acquire(6000), "consumer return did not reset the timeout");
      for (unsigned ms = 7000; ms <= 11000; ms += 1000) {
        abandon();
        require(acquire(ms) == (ms == 11000), "a consumer return was counted twice");
      }
      publish();
      reset();
      require(!acquire(12000), "new generation inherited the timeout");
      abandon();
      require(!acquire(20000), "paused Presents counted as consumer silence");
      std::puts("PASS consumer silence: only a returned publication refreshes the active ring");
    }

    // A GPU-bound game: each export's fence completes lag Presents after its
    // Present, on the direct path. The consumer follows the host's rule
    // (reshade_bridge.cpp poll_frame): the newest ready slot past its held
    // frame whose fence passed, then its held slot retires (retire_delay polls
    // later). Its held frame must keep advancing, at most every lag + 2
    // Presents; a pack over a queued ready frame would starve it.
    static void lagging_fence_handoff() {
      using s = wire::slot_state;
      for (std::uint32_t lag = 0; lag <= 3; ++lag) for (std::uint32_t retire_delay = 0; retire_delay <= 1; ++retire_delay) {
        publisher_t publisher;
        require(publisher.init(), "mapping creation failed");
        publisher.ring_.generation_ = std::make_unique<generation_t>();
        auto &generation = *publisher.ring_.generation_;
        generation.id = 3;
        auto &slots = publisher.ring_.shared_->slots;
        for (auto &slot : slots) {
          store_state(slot, generation.id, s::free);
          slot.sequence = 0;
        }
        std::vector<std::uint64_t> published(1, 0); // Sequence published at each Present (0: dropped).
        const auto fence = [&](std::uint32_t present) {
          std::uint64_t value = 0;
          for (std::uint32_t q = 1; q < published.size() && q + lag <= present; ++q) value = std::max(value, published[q]);
          return value;
        };
        std::uint64_t sequence = 0, held_sequence = 0;
        int held = -1, retiring = -1;
        std::uint32_t retire_at = 0, last_claim = 0, claims = 0;
        constexpr std::uint32_t presents = 64;
        for (std::uint32_t present = 1; present <= presents; ++present) {
          const auto index = publisher.ring_.acquire_slot(fence(present - 1));
          published.push_back(0);
          if (index != wire::slot_count) {
            slots[index].sequence = published.back() = ++sequence;
            store_state(slots[index], generation.id, s::ready);
          }
          const auto completed = fence(present);
          if (retiring >= 0 && present >= retire_at) {
            store_state(slots[retiring], generation.id, s::free);
            retiring = -1;
          }
          int selected = -1;
          std::uint64_t newest = held_sequence;
          for (std::uint32_t i = 0; i < wire::slot_count; ++i) {
            if (static_cast<int>(i) == held || wire::control_state(slots[i].control) != s::ready) continue;
            if (slots[i].sequence > newest && slots[i].sequence <= completed) {
              selected = static_cast<int>(i);
              newest = slots[i].sequence;
            }
          }
          if (selected >= 0) {
            store_state(slots[selected], generation.id, s::reading);
            if (held >= 0) {
              if (retiring >= 0) store_state(slots[retiring], generation.id, s::free);
              retiring = held;
              retire_at = present + retire_delay;
              if (!retire_delay) {
                store_state(slots[retiring], generation.id, s::free);
                retiring = -1;
              }
            }
            held = selected;
            held_sequence = newest;
            ++claims;
            if (last_claim)
              require(present - last_claim <= lag + 2, ("the consumer's held frame stalled at fence lag " + std::to_string(lag)).c_str());
            last_claim = present;
          }
        }
        require(last_claim && presents - last_claim <= lag + 2 && claims >= presents / (lag + 2),
          ("the consumer stopped receiving frames at fence lag " + std::to_string(lag)).c_str());
        std::printf("MEASURE lagging fence lag=%u retire_delay=%u published=%llu claimed=%u\n", lag, retire_delay,
          static_cast<unsigned long long>(sequence), claims);
      }
      std::puts("PASS lagging fence: the consumer's held frame keeps advancing; queued ready frames are never overwritten");
    }

    struct ring_result_t {
      double presents = 0, published = 0, dropped = 0, overwritten = 0, new_frames = 0, mean_age_ms = 0;
    };

    // The real acquire_slot serving a game's Presents (`presents`, us), each
    // pack's fence completing `pack_us` after its Present, in order, and a
    // host following its rules (reshade_bridge.cpp poll_frame, video.cpp): at
    // its 90 fps poll target, or as soon after it as one completes, it claims
    // the newest ready frame past its held one whose fence passed. Busy host
    // (live false): conversion and encode block it for 8.4-10.4 ms, it
    // re-checks every millisecond without a fence wake, and the replaced slot
    // returns at the claim. Live host (10-06, after the host fixes): a fence
    // wake claims at once; conversion and submission take 0.4 ms with two
    // pictures in flight, each completing 5.5-22 ms after its submission (the
    // live FG-on spread) and reading its slot until 5 ms before that; a
    // replaced slot returns only once its last conversion's reads completed
    // (the receiver's read-fence wait). Only `usable` slots export: the others
    // belong to another generation, which acquire_slot never takes, so three
    // is the ring before protocol 4. The producer must never write over the
    // frame that host claims next.
    static ring_result_t simulate_ring(const char *label, const std::vector<std::int64_t> &presents,
        const std::vector<std::int64_t> &pack_us, bool live, std::uint32_t usable) {
      using s = wire::slot_state;
      constexpr std::int64_t duration = 4'000'000, step = 10, stream = 11'111, threshold = stream / 4, recheck = 1'000;
      constexpr std::int64_t cpu = 400, engine = 5'000;
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      publisher.ring_.generation_ = std::make_unique<generation_t>();
      const auto id = publisher.ring_.generation_->id = 3;
      auto &slots = publisher.ring_.shared_->slots;
      for (std::uint32_t i = 0; i < wire::slot_count; ++i) {
        store_state(slots[i], i < usable ? id : id + 1, s::free);
        slots[i].sequence = 0;
      }
      const auto newest_ready = [&](int skip, std::uint64_t past, std::uint64_t completed) {
        int found = -1;
        for (std::uint32_t i = 0; i < wire::slot_count; ++i) {
          if (static_cast<int>(i) != skip && slots[i].control == wire::slot_control(id, s::ready) && slots[i].sequence > past &&
              slots[i].sequence <= completed && (found < 0 || slots[i].sequence > slots[found].sequence)) found = static_cast<int>(i);
        }
        return found;
      };
      std::uint32_t jitter = 54321; // The host's own sequence: the game's arrivals stay identical.
      const auto encode_us = [&] {
        jitter = jitter * 1664525u + 1013904223u;
        return static_cast<std::int64_t>((5.5 + 16.5 * (static_cast<double>(jitter >> 8) / 16777216.0)) * 1000.0);
      };
      struct retiring_t { int slot; std::uint64_t sequence; std::int64_t reads_done; };
      std::vector<retiring_t> retiring;
      std::deque<std::int64_t> in_flight; // Picture completions, oldest first.
      std::vector<std::int64_t> present_of(1, 0), completion_of(1, 0);
      std::uint64_t completed = 0, held_sequence = 0, published = 0, dropped = 0, overwritten = 0, claimed = 0, encodes = 0;
      int held = -1;
      std::int64_t busy_until = 0, target = 0, next_check = 0, total_age = 0, held_reads_done = 0, last_completion = 0;
      std::size_t next_present = 0;
      for (std::int64_t now = 0; now < duration; now += step) {
        retiring.erase(std::remove_if(retiring.begin(), retiring.end(), [&](const retiring_t &replaced) {
          if (replaced.reads_done > now) return false;
          if (slots[replaced.slot].control == wire::slot_control(id, s::reading) && slots[replaced.slot].sequence == replaced.sequence)
            store_state(slots[replaced.slot], id, s::free);
          return true;
        }), retiring.end());
        while (completed + 1 < completion_of.size() && completion_of[completed + 1] <= now) ++completed;
        for (; next_present < presents.size() && presents[next_present] <= now; ++next_present) {
          const auto next_claim = newest_ready(-1, held_sequence, completed);
          bool overwrote = false;
          const auto index = publisher.ring_.acquire_slot(completed, &overwrote);
          if (index == wire::slot_count) {
            ++dropped;
            continue;
          }
          require(index < usable && static_cast<int>(index) != next_claim,
            (std::string("the frame the host claims next, or another generation's slot, was written over at ") + label).c_str());
          overwritten += overwrote;
          slots[index].sequence = ++published;
          store_state(slots[index], id, s::ready);
          present_of.push_back(presents[next_present]);
          completion_of.push_back(std::max(completion_of.back(), presents[next_present] + pack_us[next_present]));
        }
        if (now < busy_until || now < next_check) continue;
        const auto selected = newest_ready(held, held_sequence, completed);
        if (selected < 0) {
          next_check = live ? now : now + recheck; // The live host's fence wake comes at the completion.
          continue;
        }
        store_state(slots[selected], id, s::reading);
        if (held >= 0) {
          if (!live || held_reads_done <= now) store_state(slots[held], id, s::free);
          else retiring.push_back({held, held_sequence, held_reads_done});
        }
        held = selected;
        held_sequence = slots[selected].sequence;
        total_age += now - present_of[held_sequence];
        ++claimed;
        target = (now - target < threshold ? target : now) + stream;
        if (live) {
          while (!in_flight.empty() && in_flight.front() <= now) in_flight.pop_front();
          auto submitted = now + cpu;
          if (in_flight.size() >= 2) {
            // Claimed and converted at the target, then waits for the oldest picture.
            submitted = std::max(submitted, in_flight.front());
            in_flight.pop_front();
          }
          const auto latency = encode_us();
          last_completion = std::max(submitted + latency, last_completion + engine);
          in_flight.push_back(last_completion);
          held_reads_done = submitted + std::max<std::int64_t>(latency - engine, 0);
          busy_until = submitted;
        } else {
          busy_until = now + 8'400 + 1'000 * static_cast<std::int64_t>(encodes++ % 3);
        }
        next_check = std::max(busy_until, target - threshold);
      }
      const double seconds = duration / 1e6;
      const ring_result_t result{presents.size() / seconds, published / seconds, dropped / seconds, overwritten / seconds,
        claimed / seconds, claimed ? total_age / 1000.0 / claimed : 0.0};
      std::printf("MEASURE export ring %s, %s host, %u slots: presents=%.0f/s published=%.0f/s dropped=%.0f/s overwritten=%.0f/s new=%.1f/s mean_claim_age=%.1f ms\n",
        label, live ? "live" : "busy", usable, result.presents, result.published, result.dropped, result.overwritten, result.new_frames,
        result.mean_age_ms);
      return result;
    }

    // Live Stellar Blade 4K evidence: at FG 4x the add-on published ~120
    // frames/s, yet the host claimed only ~50/s and ~70/s of the published
    // frames were written over after their fence passed, unclaimed. The real
    // acquire_slot serves a game presenting like the live one (FG off ~115/s,
    // FG 2x ~145/s, FG 4x ~220/s, each fence completing 5-15 ms after its
    // Present) and a busy host without any fence wake, then the live host
    // (simulate_ring): it must never write over the frame that host claims
    // next, and with four slots the host must receive min(Present rate, 90)
    // new frames per second. Then, on 10-06 15:39:44-15:40:00 after the host
    // fixes, the game ran FG 4x GPU-bound (24 NGX evaluations/s, ~95
    // Presents/s): the host claimed nearly every published frame
    // (overwritten_unconsumed ~0), yet the game dropped 27-35 Presents/s and
    // the stream had 57-65 new frames/s. Of three slots one was held, one
    // replaced and still being read, and the last held a write still queued on
    // the busy GPU or the host's next frame. With each fence completing 15-35
    // ms after its Present the three-slot model reproduces those numbers; the
    // fourth slot must take most of those Presents. The same Presents with
    // fences at 5-15 ms are the GPU-bound game's lighter scenes.
    static void ring_throughput() {
      struct mode_t {
        const char *name;
        int generated;
        double low, high, pack_low, pack_high;
        bool live, reproduces_live;
      };
      for (const mode_t mode : {mode_t{"FG off", 1, 7.5, 10.0, 5.0, 15.0, false, false},
             mode_t{"FG 2x", 2, 12.5, 15.0, 5.0, 15.0, false, false}, mode_t{"FG 4x", 4, 16.0, 20.5, 5.0, 15.0, false, false},
             mode_t{"FG off", 1, 7.5, 10.0, 5.0, 15.0, true, false}, mode_t{"FG 2x", 2, 12.5, 15.0, 5.0, 15.0, true, false},
             mode_t{"FG 4x", 4, 16.0, 20.5, 5.0, 15.0, true, false},
             mode_t{"FG 4x GPU-bound, fences 5-15 ms", 4, 38.0, 46.0, 5.0, 15.0, true, false},
             mode_t{"FG 4x GPU-bound, fences 15-35 ms (live 10-06)", 4, 38.0, 46.0, 15.0, 35.0, true, true}}) {
        std::uint32_t jitter = 12345;
        const auto between_us = [&](double low_ms, double high_ms) {
          jitter = jitter * 1664525u + 1013904223u;
          return static_cast<std::int64_t>((low_ms + (high_ms - low_ms) * (static_cast<double>(jitter >> 8) / 16777216.0)) * 1000.0);
        };
        std::vector<std::int64_t> presents, pack_us;
        for (std::int64_t real = 0; real < 4'000'000;) {
          const auto length = between_us(mode.low, mode.high);
          for (int i = 0; i < mode.generated; ++i) presents.push_back(real + length * i / mode.generated);
          real += length;
        }
        for (std::size_t i = 0; i < presents.size(); ++i) pack_us.push_back(between_us(mode.pack_low, mode.pack_high));
        const auto three = simulate_ring(mode.name, presents, pack_us, mode.live, 3);
        const auto four = simulate_ring(mode.name, presents, pack_us, mode.live, wire::slot_count);
        const std::string at = std::string(" at ") + mode.name;
        require(four.dropped <= three.dropped && four.new_frames >= three.new_frames - 0.5, ("a fourth slot delivered fewer frames" + at).c_str());
        if (!mode.reproduces_live) {
          require(four.new_frames >= 85.5, ("the host received fewer than 85.5 new frames/s" + at).c_str());
          continue;
        }
        require(three.dropped >= 25.0 && three.dropped <= 40.0 && three.new_frames >= 52.0 && three.new_frames <= 68.0 && three.overwritten <= 6.0,
          ("the three-slot model no longer reproduces the live drops" + at).c_str());
        require(four.dropped <= three.dropped / 2 && four.new_frames >= three.new_frames + 10.0, ("the fourth slot did not take the dropped Presents" + at).c_str());
      }
      std::puts("PASS export ring: the host's next frame is never written over; four slots receive the stream rate at FG off, 2x and 4x, busy or live, and take most Presents three slots dropped GPU-bound");
    }

    // The export's publication in reshade_present (present()), before the
    // game's Present: D3D12 flushes ReShade's immediate list, marks the slot
    // ready, then queues the fence signal, so the slot is ready while its
    // fence is still pending; finish_present then has nothing left to fence.
    static void present_signal(bool d3d12) {
      struct queue_t final : api::command_queue {
        std::uint64_t native = 0;
        mutable unsigned flushes = 0;
        uint64_t get_native() const override { return native; }
        void get_private_data(const uint8_t[16], uint64_t *data) const override { *data = 0; }
        void set_private_data(const uint8_t[16], const uint64_t) override {}
        api::device *get_device() override { throw std::runtime_error("unexpected queue call"); }
        api::command_queue_type get_type() const override { return api::command_queue_type::graphics; }
        void wait_idle() const override { throw std::runtime_error("unexpected queue wait"); }
        void flush_immediate_command_list() const override { ++flushes; }
        api::command_list *get_immediate_command_list() override { throw std::runtime_error("unexpected queue call"); }
        void begin_debug_event(const char *, const float[4]) override {}
        void end_debug_event() override {}
        void insert_debug_marker(const char *, const float[4]) override {}
        bool wait(api::fence, uint64_t) override { throw std::runtime_error("unexpected queue wait"); }
        bool signal(api::fence, uint64_t) override { throw std::runtime_error("unexpected queue signal"); }
        uint64_t get_timestamp_frequency() const override { return 0; }
      } queue;
      struct queue_runtime final : runtime_fixture::empty_runtime {
        api::command_queue *queue = nullptr;
        api::command_queue *get_command_queue() override { return queue; }
      } runtime;
      runtime.queue = &queue;
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      auto metadata = publisher.ring_.identity_;
      metadata.window = reinterpret_cast<std::uint64_t>(observed_foreground_window());
      metadata.generation = 1;
      publisher.runtimes_[&runtime].rendered_since_present = true;
      publisher.ring_.publish(metadata, true, &runtime);
      auto generation = pending_generation();
      generation->runtime = generation->owner_runtime = &runtime;
      com_ptr<ID3D12Fence> gate;
      com_ptr<ID3D11Device> device11;
      com_ptr<ID3D11DeviceContext> context11;
      if (d3d12) {
        require(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(generation->device12.put()))), "D3D12 device creation failed");
        D3D12_COMMAND_QUEUE_DESC queue_desc {};
        require(SUCCEEDED(generation->device12->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(generation->queue12.put()))), "D3D12 queue creation failed");
        require(SUCCEEDED(generation->device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(generation->fence12.put()))), "D3D12 shared fence creation failed");
        require(SUCCEEDED(generation->device12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(gate.put()))) &&
          SUCCEEDED(generation->queue12->Wait(gate.get(), 1)), "D3D12 queue gate failed");
        queue.native = reinterpret_cast<std::uint64_t>(generation->queue12.get());
      } else {
        generation->backend = api::device_api::d3d11;
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, device11.put(), nullptr, context11.put())), "D3D11 device creation failed");
        require(SUCCEEDED(device11->QueryInterface(IID_PPV_ARGS(generation->device11.put()))) &&
          SUCCEEDED(context11->QueryInterface(IID_PPV_ARGS(generation->context11.put()))) &&
          SUCCEEDED(generation->device11->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(generation->fence11.put()))),
          "D3D11 shared fence creation failed");
      }
      publisher.ring_.generation_ = std::move(generation);
      InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&publisher.ring_.shared_->consumer_nonce), 42);
      store_state(publisher.ring_.shared_->slots[0], 1, wire::slot_state::writing);
      publisher.present(&runtime);
      auto &g = *publisher.ring_.generation_;
      const auto &slot = publisher.ring_.shared_->slots[0];
      require(g.pending_slot == wire::slot_count && !g.signal_failed, "reshade_present did not signal the export");
      require(wire::control_state(slot.control) == wire::slot_state::ready && slot.sequence == 1 && slot.qpc == 1234,
        "reshade_present did not publish the slot");
      if (d3d12) {
        require(queue.flushes == 1, "the immediate list was not submitted before the fence signal");
        // The gate holds the queue: the slot is ready while its fence is pending.
        require(g.completed() == 0, "the D3D12 fence passed while its queue was held");
        publisher.finish_present(queue.native, 99);
        require(g.last_submitted == 1 && g.pending_slot == wire::slot_count, "finish_present fenced the export again");
        require(SUCCEEDED(gate->Signal(1)), "D3D12 gate release failed");
      }
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      while (!g.finished() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      require(g.finished() && g.completed() == 1, "the export's fence did not complete");
      std::printf("PASS %s export published ready in reshade_present, then fenced\n", d3d12 ? "D3D12" : "D3D11");
    }

    // A ring that stopped exporting is released once its work was fenced; an
    // exporting one stays.
    static void stopped_ring_release() {
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      publisher.ring_.generation_ = std::make_unique<generation_t>();
      auto &generation = *publisher.ring_.generation_;
      generation.runtime = generation.owner_runtime = owner();
      publisher.ring_.release_idle_rings(publisher_t::export_views{publisher});
      require(publisher.ring_.generation_ != nullptr, "an exporting ring was released");
      generation.runtime = nullptr;
      generation.pending_slot = 0;
      publisher.ring_.release_idle_rings(publisher_t::export_views{publisher});
      require(publisher.ring_.generation_ != nullptr, "a ring with an unfenced recording was released");
      generation.pending_slot = wire::slot_count;
      publisher.ring_.release_idle_rings(publisher_t::export_views{publisher});
      require(!publisher.ring_.generation_, "a stopped, finished ring was kept");
      std::puts("PASS stopped export ring released behind its fence");
    }

    // Attached to a texture, tells which thread destroyed it.
    struct release_probe final : IUnknown {
      std::atomic<DWORD> thread{0};
      HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **out) override { *out = nullptr; return E_NOINTERFACE; }
      ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
      ULONG STDMETHODCALLTYPE Release() override { thread = GetCurrentThreadId(); return 1; }
      void attach(api::resource texture, bool d3d12 = true) {
        constexpr GUID id {0x7a1f0c52, 0x3be4, 0x4d0e, {0x9c, 0x61, 0x25, 0xd8, 0x40, 0x7e, 0x13, 0xaf}};
        thread = 0;
        require(texture.handle && SUCCEEDED(d3d12 ? reinterpret_cast<ID3D12Resource *>(texture.handle)->SetPrivateDataInterface(id, this) :
          reinterpret_cast<ID3D11Texture2D *>(texture.handle)->SetPrivateDataInterface(id, this)), "release probe failed");
      }
    };

    template<class Condition>
    static bool eventually(const Condition &condition) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!condition()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        Sleep(1);
      }
      return true;
    }

    // The ring's shared textures are created and released on a pool thread,
    // never in the Present that needs or drops them. The Present that finds a
    // ring built publishes it; one for another source, or none for
    // missed_hold, drops it, and its destroyed device waits until its objects
    // are gone. Only this thread calls a single-threaded D3D11 device.
    static void pooled_ring(bool d3d12, bool single_threaded = false) {
      struct ring_runtime final : runtime_fixture::empty_runtime {
        uint64_t get_native() const override { return 99; }
        api::device *get_device() override { return reinterpret_cast<api::device *>(this); } // Only compared.
      } runtime;
      static release_probe probe;
      com_ptr<ID3D11Device> device11;
      com_ptr<ID3D11DeviceContext> context11;
      com_ptr<ID3D12Device> device12;
      com_ptr<ID3D12CommandQueue> queue12;
      if (d3d12) {
        D3D12_COMMAND_QUEUE_DESC desc {};
        require(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device12.put()))) &&
          SUCCEEDED(device12->CreateCommandQueue(&desc, IID_PPV_ARGS(queue12.put()))), "D3D12 device creation failed");
      } else {
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, single_threaded ? D3D11_CREATE_DEVICE_SINGLETHREADED : 0,
          nullptr, 0, D3D11_SDK_VERSION, device11.put(), nullptr, context11.put())), "D3D11 device creation failed");
      }
      const auto backend = d3d12 ? api::device_api::d3d12 : api::device_api::d3d11;
      const auto native = [](auto &d11, auto &d12) { return reinterpret_cast<std::uint64_t>(d11 ? static_cast<void *>(d11.get()) : d12.get()); };
      const auto device = native(device11, device12), queue = native(context11, queue12);
      const auto here = GetCurrentThreadId();

      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      auto &ring = publisher.ring_;
      const publisher_t::export_views views {publisher};
      source_t source;
      source.width = source.height = 32;
      source.format = DXGI_FORMAT_R10G10B10A2_UNORM;
      source.color.input = api::color_space::srgb;
      auto wider = source;
      wider.width = 64;
      // One Present's export, then the end of that Present.
      const auto present = [&](const source_t &asked) {
        const bool served = ring.serve(&runtime, asked, 42, backend, device, queue, views);
        ring.release_idle_rings(views);
        return served;
      };
      const auto build = [&](const source_t &asked) {
        ring.start_build(&runtime, asked, backend, device, queue);
        ring.build_->asked = std::chrono::steady_clock::now();
        return ring.build_;
      };

      const auto first = build(source);
      require(eventually([&] { return first->done.load(); }) && first->ring, "the ring was not built");
      require((first->thread == here) == single_threaded, single_threaded ?
        "a pool thread called a single-threaded device" : "the Present built its ring itself");
      require(!ring.published_metadata_.generation && present(source) && ring.published_runtime_ == &runtime,
        "the Present that found the ring ready did not publish it");
      const auto &published = ring.published_metadata_;
      require(published.generation == ring.generation_->id && published.accepted_consumer_nonce == 42 &&
          published.packed_width == 64 && published.packed_height == 32 && published.ready_fence_handle &&
          std::all_of(std::begin(published.texture_handles), std::end(published.texture_handles), [](auto handle) { return handle != 0; }),
        "the published ring is not the one that was asked for");
      require(present(source) && ring.generation_->id == published.generation, "a matching ring was replaced");

      probe.attach(ring.generation_->texture(0), d3d12);
      ring.deactivate(&runtime);
      ring.release_idle_rings(views);
      require(!ring.generation_, "the stopped ring was kept");
      if (single_threaded) require(!ring_jobs().busy(), "a single-threaded device's ring was released on a pool thread");
      require(eventually([&] {
        if (context11) context11->Flush(); // Until then a D3D11 texture may outlive its last reference.
        return probe.thread != 0;
      }), "the stopped ring was not released");
      if (d3d12) require(probe.thread != here, "the Present released the ring's memory itself");

      const auto generation = ring.next_generation_;
      if (!single_threaded) { // Its ring is ready before any other Present could drop it.
        auto dropped = build(source);
        present(wider);
        require(dropped->cancelled, "a ring being built for another source was kept");
        require(eventually([&] { return present(wider); }) && published.packed_width == 128 && published.generation == generation + 1,
          "the changed source got no ring of its own");
        ring.deactivate(&runtime);
        dropped = build(source);
        dropped->asked -= export_ring::missed_hold;
        ring.release_idle_rings(views);
        require(dropped->cancelled && !ring.build_, "a ring that no Present asks for any more was kept");
        dropped = build(source);
        publisher.device_destroyed(nullptr);
        require(ring.build_ == dropped, "another device's end dropped the ring being built");
        publisher.device_destroyed(runtime.get_device());
        require(!ring.build_ && dropped.use_count() == 1 && !ring_jobs().busy(), "a destroyed device did not wait for the ring being built on it");
      }
      std::printf("PASS %s export ring built and released %s\n", d3d12 ? "D3D12" : single_threaded ? "single-threaded D3D11" : "D3D11",
        single_threaded ? "on the presenting thread" : "on a pool thread, published by a later Present, dropped with its source, its Presents or its device");
    }

    // ExitProcess ends every other thread, the pool's too, before the DLLs
    // detach. A game that destroys its device only then (here in a fiber-local
    // callback, which runs at that point) must not wait for a job that can no
    // longer end. main runs exit_during_ring_job as that game, in a child.
    static constexpr char exit_argument[] = "--exit-during-a-ring-job";
    static constexpr DWORD waited_at_exit = 23;
    static void exit_during_ring_job() {
      static std::atomic<bool> running {false};
      run_ring_job(false, [] {
        running = true;
        Sleep(INFINITE);
      });
      require(eventually([] { return running.load(); }), "the ring job did not start");
      const auto at_exit = FlsAlloc([](void *) {
        sunshine_game3d::pool::wait_jobs(ring_jobs());
        TerminateProcess(GetCurrentProcess(), waited_at_exit);
      });
      require(at_exit != FLS_OUT_OF_INDEXES && FlsSetValue(at_exit, &running), "no callback at process exit");
      ExitProcess(0);
    }
    static void process_exit_during_ring_job() {
      wchar_t path[32768];
      const auto length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
      require(length && length < std::size(path), "the test program has no path");
      std::wstring command = L"\"" + std::wstring(path) + L"\" ";
      command.append(std::begin(exit_argument), std::end(exit_argument) - 1);
      STARTUPINFOW startup {sizeof(startup)};
      PROCESS_INFORMATION child {};
      require(CreateProcessW(path, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child), "cannot start the exiting process");
      const bool ended = WaitForSingleObject(child.hProcess, 5000) == WAIT_OBJECT_0;
      DWORD code = 0;
      if (ended) GetExitCodeProcess(child.hProcess, &code);
      else TerminateProcess(child.hProcess, 1);
      CloseHandle(child.hThread);
      CloseHandle(child.hProcess);
      require(ended, "a process that ended during a ring job hung");
      require(code == waited_at_exit, "the exiting process did not reach its wait for the ring job");
      std::puts("PASS a device destroyed at process exit waits for no pool job");
    }

    // One compositor serves the ring's slots, with a stereo image in the
    // export's own size and format. That of a closed overlay goes while the
    // ring keeps exporting, once idle for 10 s and once the GPU passed its last
    // composition, on a pool thread.
    static void idle_overlay_release() {
      static release_probe probe;
      publisher_t publisher;
      require(publisher.init(), "mapping creation failed");
      publisher.ring_.generation_ = std::make_unique<generation_t>();
      auto &generation = *publisher.ring_.generation_;
      generation.runtime = generation.owner_runtime = owner();
      generation.backend = api::device_api::d3d12;
      generation.source.width = generation.source.height = 32;
      generation.source.format = DXGI_FORMAT_R10G10B10A2_UNORM;
      generation.source.color.input = api::color_space::srgb;
      require(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(generation.device12.put()))) &&
        SUCCEEDED(generation.device12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(generation.fence12.put()))), "D3D12 fence creation failed");
      ReShadeVersion = "6.10.0";
      require(!publisher.ring_.build_overlay(DXGI_FORMAT_R8G8B8A8_UNORM), "the overlay of a ReShade whose GUI was not compared was accepted");
      ReShadeVersion = "6.9.1";
      require(publisher.ring_.build_overlay(DXGI_FORMAT_R8G8B8A8_UNORM) && eventually([&] { return generation.overlay->ready(); }),
        "the overlay's compositor was not built");
      const auto scene = generation.overlay->scene();
      const auto desc = reinterpret_cast<ID3D12Resource *>(scene.handle)->GetDesc();
      require(desc.Width == 64 && desc.Height == 32 && desc.Format == generation.source.format, "the overlay's stereo image is not an export's");
      probe.attach(scene);
      generation.last_submitted = 6;
      generation.composed_sequence = 5;
      const auto kept = [&](int closed_seconds, std::uint64_t completed) {
        generation.composed_at = std::chrono::steady_clock::now() - std::chrono::seconds(closed_seconds);
        require(SUCCEEDED(generation.fence12->Signal(completed)), "D3D12 fence signal failed");
        publisher.ring_.release_idle_rings(publisher_t::export_views{publisher});
        require(publisher.ring_.generation_ != nullptr, "an exporting ring was released with its overlay");
        return generation.overlay != nullptr;
      };
      require(kept(9, 5), "a compositor idle for 9 s was released");
      require(kept(11, 4), "a compositor was released before the GPU passed its composition");
      require(!kept(11, 5), "a closed overlay kept its compositor while the ring exported");
      require(eventually([&] { return probe.thread != 0; }) && probe.thread != GetCurrentThreadId(), "the Present released the overlay's memory itself");
      std::puts("PASS closed overlay's compositor released after 10 s, behind the ring's fence, on a pool thread");
    }

    static void d3d12_async_ring() {
      publisher_t publisher;
      require(publisher.init(), "Async ring mapping creation failed");
      activate(publisher);
      // Drain the native test queue before publisher destruction, even when an
      // assertion throws. The publisher remains the sole owner of copy sources.
      exporter_async_fixture::gpu_t gpu;
      auto next = std::make_unique<generation_t>();
      next->runtime = next->owner_runtime = owner();
      next->id = 1; next->nonce = 42; next->native_swapchain = 99;
      next->source.width = exporter_async_fixture::width / 2;
      next->source.height = exporter_async_fixture::height;
      next->source.format = DXGI_FORMAT_R8G8B8A8_UNORM;
      require(next->open_native(api::device_api::d3d12, reinterpret_cast<std::uint64_t>(gpu.device.get()),
        reinterpret_cast<std::uint64_t>(gpu.queue.get())) && next->allocate(), "Async ring production allocations failed");
      publisher.ring_.generation_ = std::move(next);
      auto &generation = *publisher.ring_.generation_;
      InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&publisher.ring_.shared_->consumer_nonce), 42);
      const auto queue = reinterpret_cast<std::uint64_t>(gpu.queue.get());
      std::array<IUnknown *, wire::slot_count> expected_sources{};
      std::array<std::uint64_t, wire::slot_count> timestamps{};

      auto record = [&](unsigned pattern, unsigned index) {
        auto source = gpu.prepare(pattern);
        const auto source_pointer = reinterpret_cast<IUnknown *>(source.get());
        const auto sequence = generation.last_submitted + 1;
        generation.pending_slot = index;
        generation.pending_qpc = 1000 + sequence;
        generation.pending_ui_parallax_uv = float(sequence) * .001f;
        exporter_async_fixture::native_commands commands;
        commands.native = gpu.copies[pattern].commands.get();
        generation.submit(&commands, {reinterpret_cast<std::uint64_t>(source.get())}, index, sequence);
        require(generation.last_submitted == sequence, "Production generation failed to record an asynchronous copy");
        require(publisher.ring_.acquire_slot(generation.completed()) == wire::slot_count,
          "An unfenced pending recording admitted another export");
        source.reset(); // Only production slot ownership keeps this source alive.
        expected_sources[index] = source_pointer;
        for (unsigned slot = 0; slot != wire::slot_count; ++slot) {
          if (expected_sources[slot]) require(generation.submitted_sources[slot].get() == expected_sources[slot],
            "A later copy released a different slot's in-flight source");
        }
        gpu.submit_and_read(pattern, generation.textures12[index].get());
        publisher.finish_present(queue, 99);
        require(generation.pending_slot == wire::slot_count && !generation.signal_failed,
          "Native finish_present did not submit the copy's fence");
        require(wire::control_state(publisher.ring_.shared_->slots[index].control) == wire::slot_state::ready &&
          publisher.ring_.shared_->slots[index].sequence == sequence && publisher.ring_.shared_->slots[index].qpc == 1000 + sequence,
          "A queued export lost slot ownership, sequence or timestamp");
        require(publisher.ring_.shared_->slots[index].cursor_plane_flags == wire::cursor_plane_present &&
            publisher.ring_.shared_->slots[index].ui_parallax_uv == float(sequence) * .001f,
          "A queued export inherited another frame's cursor plane");
        publisher.ring_.next_slot_ = (index + 1) % wire::slot_count;
      };

      gpu.hold();
      // No CPU or GPU completion wait between these independent copies, one per slot.
      // The old one-copy admission gate fails on the second acquisition.
      for (unsigned index = 0; index != wire::slot_count; ++index) {
        require(generation.completed() == 0, "GPU gate released before asynchronous admission was tested");
        require(publisher.ring_.acquire_slot(generation.completed()) == index,
          "An incomplete earlier export prevented filling a different ring slot");
        record(index, index);
        timestamps[index] = publisher.ring_.shared_->slots[index].qpc;
      }
      require(generation.last_submitted == wire::slot_count && generation.completed() == 0 && !generation.finished(),
        "Async regression did not leave every production copy in flight");
      const auto admission_start = GetTickCount64();
      require(publisher.ring_.acquire_slot(generation.completed()) == wire::slot_count,
        "One more in-flight copy exceeded the bounded ring");
      // A receiver may discard an unfinished publication without reading it.
      // Free is a host ownership state, not evidence of producer completion.
      store_state(publisher.ring_.shared_->slots[0], 1, wire::slot_state::free);
      store_state(publisher.ring_.shared_->slots[1], 1, wire::slot_state::reading);
      require(publisher.ring_.acquire_slot(generation.completed()) == wire::slot_count,
        "An unfinished free/reading/ready slot was overwritten");
      require(GetTickCount64() - admission_start < 1000, "Backpressure blocked CPU admission for a second");
      for (unsigned index = 0; index != wire::slot_count; ++index)
        require(publisher.ring_.shared_->slots[index].sequence == index + 1 && publisher.ring_.shared_->slots[index].qpc == timestamps[index],
          "Rejected admission modified an in-flight slot's identity");

      gpu.release();
      auto wait_completed = [&](std::uint64_t sequence) {
        const auto deadline = GetTickCount64() + 2000;
        while (generation.completed() < sequence && GetTickCount64() < deadline) Sleep(1);
        require(generation.completed() == sequence, "Queued export fences failed to complete within two seconds");
      };
      wait_completed(wire::slot_count);
      for (unsigned index = 0; index != wire::slot_count; ++index) gpu.check_pixels(index);
      require(generation.finished(), "Completed async copies left their generation in flight");
      require(wire::control_state(publisher.ring_.shared_->slots[1].control) == wire::slot_state::reading,
        "Producer completion stole the receiver's reading slot");

      // GPU completion permits reuse only after the host releases its claim.
      for (auto &slot : publisher.ring_.shared_->slots) store_state(slot, 1, wire::slot_state::reading);
      require(publisher.ring_.acquire_slot(generation.completed()) == wire::slot_count,
        "Completed producer work overwrote a receiver-owned slot");
      store_state(publisher.ring_.shared_->slots[0], 1, wire::slot_state::free);
      require(publisher.ring_.acquire_slot(generation.completed()) == 0, "Released completed slot did not resume exports");
      record(wire::slot_count, 0);
      wait_completed(wire::slot_count + 1);
      gpu.check_pixels(wire::slot_count);
      for (unsigned index = 1; index != wire::slot_count; ++index)
        require(wire::control_state(publisher.ring_.shared_->slots[index].control) == wire::slot_state::reading &&
          publisher.ring_.shared_->slots[index].sequence == index + 1 && publisher.ring_.shared_->slots[index].qpc == timestamps[index],
          "Resumed export changed a different receiver-owned slot");
      store_state(publisher.ring_.shared_->slots[0], 1, wire::slot_state::reading);
      store_state(publisher.ring_.shared_->slots[2], 1, wire::slot_state::ready);
      require(publisher.ring_.acquire_slot(generation.completed()) == 2, "Completed unclaimed ready slot could not be reused");
      store_state(publisher.ring_.shared_->slots[2], 1, wire::slot_state::ready); // No copy was recorded by this final ownership check.
      std::printf("PASS native D3D12 async ring: %u gated copies, backpressure on one more, independent source pixels, free/ready/reading ownership, delayed recovery\n", wire::slot_count);
    }

    static void native_sharing(bool d3d12, DXGI_FORMAT format) {
      com_ptr<ID3D11Device> receiver;
      com_ptr<ID3D11DeviceContext> receiver_context;
      require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, receiver.put(), nullptr, receiver_context.put())), "D3D11 receiver device failed");
      com_ptr<ID3D11Device5> receiver5;
      require(SUCCEEDED(receiver->QueryInterface(IID_PPV_ARGS(receiver5.put()))), "D3D11 receiver fence interface unavailable");

      com_ptr<ID3D11Device> producer11;
      com_ptr<ID3D11DeviceContext> context11;
      com_ptr<ID3D12Device> producer12;
      com_ptr<ID3D12CommandQueue> queue12;
      generation_t generation;
      generation.source.width = generation.source.height = 32;
      generation.source.format = format;
      if (d3d12) {
        require(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(producer12.put()))), "D3D12 producer device failed");
        D3D12_COMMAND_QUEUE_DESC queue_desc {};
        require(SUCCEEDED(producer12->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(queue12.put()))), "D3D12 producer queue failed");
        require(generation.open_native(api::device_api::d3d12, reinterpret_cast<std::uint64_t>(producer12.get()), reinterpret_cast<std::uint64_t>(queue12.get())) && generation.allocate(), "production D3D12 allocation failed");
      } else {
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, producer11.put(), nullptr, context11.put())), "D3D11 producer device failed");
        require(generation.open_native(api::device_api::d3d11, reinterpret_cast<std::uint64_t>(producer11.get()), reinterpret_cast<std::uint64_t>(context11.get())) && generation.allocate(), "production D3D11 allocation failed");
      }

      for (const auto &handle : generation.texture_handles) {
        com_ptr<ID3D11Texture2D> imported;
        require(SUCCEEDED(receiver5->OpenSharedResource1(handle.get(), IID_PPV_ARGS(imported.put()))), "receiver could not import a production texture");
        D3D11_TEXTURE2D_DESC desc {};
        imported->GetDesc(&desc);
        require(desc.Width == 64 && desc.Height == 32 && desc.Format == format, "production shared texture dimensions/format changed at import");
      }
      com_ptr<ID3D11Fence> imported_fence;
      require(SUCCEEDED(receiver5->OpenSharedFence(generation.fence_handle.get(), IID_PPV_ARGS(imported_fence.put()))), "receiver could not import the production ready fence");
      generation.last_submitted = 1;
      if (d3d12) {
        require(SUCCEEDED(generation.queue12->Signal(generation.fence12.get(), 1)), "D3D12 shared signal failed");
      } else {
        require(SUCCEEDED(generation.context11->Signal(generation.fence11.get(), 1)), "D3D11 shared signal failed");
        generation.context11->Flush();
      }
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      while (imported_fence->GetCompletedValue() < 1 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      require(imported_fence->GetCompletedValue() == 1, "shared producer signal was not visible to receiver");
    }
  };
}  // namespace

int main(int argc, char **argv) {
  try {
    // The publishers' window is the foreground window, whatever the PC shows in front during the run.
    test_foreground_window.store(GetDesktopWindow(), std::memory_order_release);
    if (argc == 2 && std::strcmp(argv[1], "--scene-strength") == 0) {
      publisher_tests::adaptive_ui_source_provenance();
      publisher_tests::source_alpha_scope_lifetime();
      publisher_tests::retained_depth_decision();
      publisher_tests::pending_scene_identity();
      publisher_tests::camera_missing_holds_projection_scene();
      publisher_tests::one_camera_keeps_its_placement_across_its_copies();
      publisher_tests::automatic_raw_and_matrix_resolver();
      publisher_tests::automatic_raw_and_matrix_resolver(true);
      std::puts("PASS: current scene strength and cached FG publication (CPU only)");
      return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--ui-status") == 0) {
      publisher_tests::normalized_ui_input_preserves_source_authority();
      publisher_tests::normalized_ui_scene_match_only_gates_adaptive_evidence();
      publisher_tests::source_alpha_scope_lifetime();
      publisher_tests::ui_source_choice_and_runtime_lifetime();
      std::puts("PASS: normalized UI input authority, adaptive association, publication and lifecycle cleanup (CPU only)");
      return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--depth-provenance") == 0) {
      publisher_tests::copied_depth_provenance();
      std::puts("PASS: consumed SDK depth preservation provenance (CPU only)");
      return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--async-ring") == 0) {
      // Opt-in GPU regression; a stuck driver must not leave the game-like gate
      // waiting indefinitely. The process exits before this detached watchdog.
      std::thread([] {
        Sleep(15000);
        std::fputs("FAIL async exporter ring watchdog\n", stderr);
        TerminateProcess(GetCurrentProcess(), 3);
      }).detach();
      publisher_tests::d3d12_async_ring();
      return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], publisher_tests::exit_argument) == 0) {
      publisher_tests::exit_during_ring_job();
      return 0;
    }
    require(argc == 1, "usage: reshade_exporter_tests [--async-ring|--depth-provenance|--scene-strength|--ui-status]");
    publisher_tests::copied_depth_provenance();
    publisher_tests::adaptive_ui_source_provenance();
    publisher_tests::normalized_ui_input_preserves_source_authority();
    publisher_tests::normalized_ui_scene_match_only_gates_adaptive_evidence();
    publisher_tests::source_alpha_scope_lifetime();
    publisher_tests::ui_source_choice_and_runtime_lifetime();
    publisher_tests::retained_depth_decision();
    publisher_tests::frame_record_mirrors_depth_decisions();
    publisher_tests::automatic_ui_lifetime();
    publisher_tests::pending_scene_identity();
    publisher_tests::camera_missing_holds_projection_scene();
    publisher_tests::one_camera_keeps_its_placement_across_its_copies();
    publisher_tests::automatic_raw_and_matrix_resolver();
    publisher_tests::automatic_raw_and_matrix_resolver(true);
    publisher_tests::session_teardown_ownership();
    publisher_tests::process_detach_lifetime();
    publisher_tests::present_invalidation();
    publisher_tests::window_owner_model();
    publisher_tests::window_owner_native();
    publisher_tests::contended_reload();
    publisher_tests::contended_present();
    publisher_tests::overlay_reload();
    publisher_tests::disabled_native_reload_lifetime();
    publisher_tests::native_effects_reload_keeps_owner();
    publisher_tests::runtime_reset_releases_ring();
    publisher_tests::timing_window_length();
    publisher_tests::present_gap_measurement();
    publisher_tests::color_contract();
    publisher_tests::export_pause_classes();
    publisher_tests::consumer_protocol_refusal();
    publisher_tests::own_stereo_word();
    publisher_tests::bounded_retirement();
    publisher_tests::d3d12_deferred_signal(false);
    publisher_tests::d3d12_deferred_signal(true);
    publisher_tests::slot_policy();
    publisher_tests::consumer_silence();
    publisher_tests::lagging_fence_handoff();
    publisher_tests::ring_throughput();
    publisher_tests::present_signal(true);
    publisher_tests::present_signal(false);
    publisher_tests::stopped_ring_release();
    publisher_tests::pooled_ring(true);
    publisher_tests::pooled_ring(false);
    publisher_tests::pooled_ring(false, true);
    publisher_tests::process_exit_during_ring_job();
    publisher_tests::idle_overlay_release();
    publisher_tests::native_sharing(false, DXGI_FORMAT_R10G10B10A2_UNORM);
    publisher_tests::native_sharing(true, DXGI_FORMAT_R10G10B10A2_UNORM);
    publisher_tests::native_sharing(false, DXGI_FORMAT_R16G16B16A16_FLOAT);
    publisher_tests::native_sharing(true, DXGI_FORMAT_R16G16B16A16_FLOAT);
    std::puts("PASS: exporter lifecycle, native D3D12 deferred publication, production D3D11/D3D12 sharing");
    return 0;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
  }
}
