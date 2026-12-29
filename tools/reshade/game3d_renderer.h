// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "game3d_stereo_contract.h"
#include "game3d_ui_plane.h"
#include "game3d_alpha_auto.h"
#include "game3d_ui_adaptive.h"
#include <windows.h>
#include <reshade_api.hpp>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>

namespace sunshine_game3d {
  // Byte-for-byte layout of game3d_native.hlsl b0. No ReShade FX uniforms.
  struct render_parameters {
    float strength = 50.f;
    std::int32_t depth_view = 0;
    // bit 0 indicates depth. Bits 8..23 hold the consumer Volume percentage.
    std::uint32_t depth_ready = 0;
    // bit 0 indicates a placement. Bits 8..19 and 20..31 hold the bar columns
    // and rows around the depth's picture (sunshine_scene_depth::view_bars).
    std::uint32_t camera_ready = 0;
    std::int32_t coordinate_basis = 0;
    float depth_scale = 0.f, strength_blend = 0.f;
    float disparity_limit_uv = default_disparity_limit_uv;
    std::array<float, 2> projection{}, raw_depth_range{0.f, 1.f};
    std::array<float, 2> convergence{}, jitter{};
    std::array<float, 4> depth_rect{0.f, 0.f, 1.f, 1.f};
  };
  static_assert(sizeof(render_parameters) == 80);
  static_assert(offsetof(render_parameters, disparity_limit_uv) == 28);

  // Semantic input contract. API versions, feature IDs and generated-frame
  // capture/reuse rules belong to providers, not stereo rendering. An absent
  // captured view is unavailable; it must never fall back to current color.
  enum class ui_input_kind { unavailable, current_color_alpha, captured_color_alpha, dedicated_mask, hudless_difference };
  struct ui_detection_inputs {
    // Provider-admitted, current native captures, each candidate in its own
    // slot (UI framework E1): masks are the UIAlpha tag (R, or A of an
    // A8_UNORM image: ui_alpha_flags), the tagged UIColorAndAlpha (A, never
    // the offscreen UI layer) and the Backbuffer tag (A); layer is the
    // offscreen UI layer copy (A). Selection among them is the shader's
    // (ui_selection::decide), not this order.
    std::array<reshade::api::resource_view, 3> masks{}; // UI alpha R (or A), UI color tag A, backbuffer A.
    reshade::api::resource_view layer{};
    // Stored Sunshine_UIDetectionFlags of the layer slot: ui_layer::detection_flags
    // of the offered layer (game3d_ui_detection_contract.h).
    std::uint32_t layer_flags = 0;
    // Stored Sunshine_UIDetectionFlags of the UIAlpha slot:
    // ui_detection::stored_ui_alpha_in_alpha for an A8_UNORM UIAlpha, else 0.
    std::uint32_t ui_alpha_flags = 0;
    // The acceptance signature of each offered kind (A1): its typed DXGI format
    // and the swapchain color space. A kind left at format zero, or a zero color
    // space, takes the renderer's own view format and color space.
    candidate_signatures signatures;
    reshade::api::resource_view hudless{};
    bool current_color = false;
    // A generated Present (UI framework T1): one that offers no input while it
    // still presents the frame of the last Present that offered a UI tag, by
    // depth's window (ui_evidence::generated_in_window; the reported
    // generated count where that Present's presenting floor was 0), or one
    // that re-offers exactly the last detecting Present's snapshots under FG
    // (ui_evidence::same_snapshot_inputs); also a real one that nobody sees
    // while no status sample is due (ui_input::acquire). It never detects: it
    // shows the last real decision, or has no mask
    // (ui_temporal::detection_state::arbitrate).
    bool hold_previous = false;
    // The game's own final color from the HUD-less image's tag batch (Streamline
    // Backbuffer). When present, HUD-less is compared with it exactly, and
    // hudless_presents_ago is not used.
    reshade::api::resource_view hudless_pair{};
    // Otherwise counting proposes the color presented this many Presents ago
    // (ui_evidence::pair_hudless_offer): the retained color, or the current one
    // for zero, as under frame generation for a late first offer and every
    // later offer of the same snapshot. Such a pair is inexact; only V2
    // validates its pixels.
    std::uint32_t hudless_presents_ago = 0;
    static constexpr std::uint32_t max_retained_presents = 2;
    // The pair is known to show one game frame: a same-batch Backbuffer
    // (E2). Only then may a difference covering the whole frame mean
    // full-screen UI rather than a mismatched pair.
    bool hudless_exact = false;
    // The provider offered this same inexact HUD-less snapshot on the
    // previous render, whatever tags come with it: the detection pushes
    // ui_detection::per_frame_reoffer (T1).
    bool hudless_reoffer = false;
    // With an exact pair: the offered declared tags (candidate bits UIAlpha,
    // UI color) not captured in the pair's tag batch. The detection pushes
    // them from ui_detection::per_frame_unaligned_shift, so the one-way test
    // does not judge them (A2, E2).
    std::uint32_t unaligned_declared = 0;
  };
  struct ui_render_input {
    ui_input_kind kind = ui_input_kind::unavailable;
    reshade::api::resource_view view{};
    ui_plane_parameters plane;
    const alpha_auto_source *automatic{};
    const ui_adaptive::source *adaptive{};
    ui_mask_channel channel = ui_mask_channel::alpha;
    const ui_detection_inputs *detection{};
    bool available() const {
      return kind == ui_input_kind::current_color_alpha ||
        ((kind == ui_input_kind::captured_color_alpha || kind == ui_input_kind::dedicated_mask ||
          kind == ui_input_kind::hudless_difference) && view.handle) ||
        (detection && (detection->current_color || detection->hudless.handle || detection->hold_previous ||
          detection->masks[0].handle || detection->masks[1].handle || detection->masks[2].handle ||
          detection->layer.handle));
    }
  };
  struct render_frame_input {
    reshade::api::resource color{};
    reshade::api::resource_view depth{};
    // Resolved depth encoding, paired camera conversion, jitter and stereo
    // controls; readiness belongs to this frame, never to an SDK capability.
    render_parameters scene;
    ui_render_input ui;
    // The depth was captured for this frame rather than reused from an
    // earlier one. Hidden-scene evidence is valid only for current depth.
    bool depth_current = true;
    // Dump 3D is armed for this Present: a pack recorded for it also records
    // the full conditioning, even where the pack would show the source mono,
    // so that the dump's diagnostic textures describe this render.
    bool diagnostic_armed = false;
    // Nonzero only when the depth view's content is immutable for this value
    // (the provider's capture epoch, source and sequence). Equal values with
    // the same view and parameters let the renderer keep its depth candidate
    // and vertical field from the last recorded conditioning; zero (unknown)
    // always records them.
    std::uint64_t depth_identity = 0;
    // Something reads this Present's export or diagnostics (a consumer is
    // attached, or Dump 3D is armed): only then does an adaptive-probe frame
    // record its conditioning at once for the probe. Without it no probe is
    // submitted, the conditioning stays owed like any other, and placement
    // keeps its scope and held position, so the first frame with a reader
    // probes at once.
    bool adaptive_probe = true;
    // A deferred pack can omit the symmetric field when only its per-eye
    // fields will be consumed. Diagnostics and probes require both.
    bool final_field_required = true;
  };

  // Current positive display bound after strength and blend. Scene admission
  // is a separate concern; keep this arithmetic shared by UI observation and
  // export, in SunshineBoundFinalParallax's multiplication order.
  inline float display_parallax_cap_uv(const render_parameters &p) {
    if (!std::isfinite(p.strength) || !std::isfinite(p.strength_blend) ||
        !std::isfinite(p.disparity_limit_uv) || p.disparity_limit_uv <= 0.f || p.disparity_limit_uv > .04f)
      return 0.f;
    float cap = p.disparity_limit_uv * std::max(p.strength, 0.f);
    cap *= .01f;
    cap *= std::clamp(p.strength_blend, 0.f, 1.f);
    return std::min(cap, .04f);
  }

  // Export-only conversion of an already admitted live scene and its consumed
  // UI fraction. Scene admission remains owned by the scene controller; this
  // does not infer depth, choose a plane, or advance an adaptive policy. The
  // multiplication order matches SunshineBoundFinalParallax in the shader.
  // Diagnostic views and unsupported dimensions have no shifted game UI.
  inline float admitted_ui_parallax_uv(const render_parameters &p, const ui_plane_parameters &plane,
      bool scene_admitted, bool ui_enabled, std::uint32_t width, std::uint32_t height) {
    if (!scene_admitted || !ui_enabled || !width || !height || width > 3840 || height > 3840 ||
        !p.depth_ready || !p.camera_ready || p.depth_view != 0 || plane.mode != ui_plane_mode::display_fraction ||
        !std::isfinite(plane.inverse_depth) || plane.inverse_depth < 0.f || plane.inverse_depth > .75f)
      return 0.f;
    return plane.inverse_depth * display_parallax_cap_uv(p);
  }

  // Borrowed only during the current render lease. Diagnostic copies must be
  // recorded before the next render reuses these textures. The conditioning
  // textures (candidate, vertical, final field, eye field) hold the last
  // RECORDED conditioning: a render whose pack is owed records it with that
  // pack, and an owed pack that shows the source mono records none unless
  // Dump 3D is armed (render_frame_input::diagnostic_armed). The vertical
  // majorant is complete only where Dump 3D is armed or render() recorded the
  // conditioning; an owed pack otherwise leaves its intermediate.
  struct diagnostic_resources {
    reshade::api::resource source{}, candidate{}, vertical_majorant{}, vertical_field{}, final_field{}, sbs{}, ui_source{};
    // Both eyes' horizontal fields, twice the field height (left-eye rows, then
    // right-eye rows), up to 3840 pixels per side; not a dump artifact. Empty
    // while a test turned the eye limiter off (renderer::set_eye_limiter).
    reshade::api::resource eye_field{};
    // sbs holds 10-bit PQ code values (renderer::set_pq_output: Rec.2020,
    // ST 2084, R10G10B10A2_UNORM) instead of FP16 scRGB.
    bool sbs_pq{};
  };

  // GPU time of the live render stages over a reporting window, in ms. Inputs
  // covers work the caller records after begin_gpu_profile (depth and UI
  // captures); pack is zero on frames nothing consumed. Recorded only while
  // the add-on's Diagnostics switch is on (game3d_diagnostics.h).
  struct gpu_timing {
    // Conditioning is split into PQ linearization, depth candidate, and the
    // vertical and horizontal scans (the latter includes UI placement passes).
    // A pack records the conditioning it owes first, so these stages time the
    // conditioning itself wherever it was recorded; they are zero on frames
    // that recorded none (no pack, or a pack that shows the source mono).
    enum stage { inputs, source, detection, linearize, candidate, vertical, horizontal, eyes, pack, total, stage_count };
    std::uint32_t frames{};
    std::array<double, stage_count> mean_ms{}, max_ms{};
    // Why marked frames did not count. The profile may never have started,
    // or the Diagnostics switch is off (disabled: no timestamps are recorded);
    // a frame's slot can be reused before its completion fence passed, or
    // after it passed with results ReShade never returned; or a read frame
    // lacked its render mark.
    enum class profile_state : std::uint8_t { not_started, ready, no_timestamp_frequency, no_query_heap, disabled };
    profile_state state = profile_state::not_started;
    std::uint32_t dropped_fence_pending{}, dropped_unresolved{}, incomplete{};
  };
  inline const char *name(gpu_timing::profile_state value) {
    switch (value) {
      case gpu_timing::profile_state::ready: return "ready";
      case gpu_timing::profile_state::no_timestamp_frequency: return "no_timestamp_frequency";
      case gpu_timing::profile_state::no_query_heap: return "no_query_heap";
      case gpu_timing::profile_state::disabled: return "disabled";
      default: return "not_started";
    }
  }

  // The UI detection constants (b2) behind the mask a render consumed, for
  // Dump 3D replay. A held mask (a generated Present showing a real frame's
  // decision, T1) reports the run that made it.
  struct ui_detection_snapshot {
    enum class run_state : std::uint8_t { inactive, ran, held };
    run_state state = run_state::inactive;
    // accepted: the pushed Sunshine_UIAcceptedCandidates (b2 word 2), the
    // accepted candidates in candidate-bit positions.
    std::uint32_t candidates{}, threshold_bits{}, accepted{};
    // flags is the full pushed Sunshine_UIDetectionFlags word; stored_flags is
    // the offscreen UI layer slot's stored part, never a per-frame bit.
    std::uint32_t flags{}, stored_flags{};
    std::uint32_t held_presents{}; // Consecutive generated Presents that applied the mask.
    // b2 word 4 (Sunshine_UIPreUIThreshold, float32 bits): the offscreen UI
    // layer's pair threshold with the presented color, zero without a layer,
    // when the two are not comparable or on a frame that is not a detection
    // sample (H1 d).
    std::uint32_t pre_ui_threshold_bits{};
  };
  inline const char *name(ui_detection_snapshot::run_state value) {
    switch (value) {
      case ui_detection_snapshot::run_state::ran: return "ran";
      case ui_detection_snapshot::run_state::held: return "held";
      default: return "inactive";
    }
  }

  struct alpha_probe_counters {
    std::uint64_t submitted = 0, mapped = 0; // Recorded probes and native Map calls.
    std::uint64_t scene_evidence = 0; // Recorded hidden-scene evidence passes (one per evaluated sample).
  };

  // A size that renderer::configure refuses. Only a window resized by hand has
  // one, so the panel and one log line name it (automatic_phase::odd_size).
  constexpr bool odd_size(std::uint32_t width, std::uint32_t height) { return width % 2 || height % 2; }

  // One runtime owns its GPU working set. All passes run on ReShade's graphics
  // queue; borrowed depth is consumed entirely within the owner's read lease.
  class renderer {
  public:
    renderer();
    ~renderer();
    renderer(const renderer &) = delete;
    renderer &operator=(const renderer &) = delete;
    // Background preparation (production shader only; the exporter's live
    // path) compiles missing entry points on the thread pool, then builds the
    // renderer's GPU objects there too, including those its first render
    // used to create (docs/reshade-sbs.md, renderer start). Every such call
    // returns at once: false while either is pending, preparing() then
    // distinguishes that from an unusable mode, and the call that finds the
    // build ready only adopts it. A failed build is not retried until the
    // configuration changes or the runtime resets. The synchronous path
    // (replay and fixtures) builds on the calling thread.
    bool configure(reshade::api::effect_runtime *runtime, reshade::api::resource backbuffer,
      reshade::api::color_space color, std::string_view source_override = {}, bool prepare_in_background = false);
    bool preparing() const { return preparing_; }
    // A destroyed device ends every background build on it, whichever
    // renderer started it: waits while a build step is in progress (one
    // device call) or a retired renderer is released, then releases what was
    // built. Called from destroy_device, which still owns the device, outside
    // every lock a build takes.
    static void device_destroyed(reshade::api::device *device);
#ifdef SUNSHINE_GAME3D_RENDERER_TEST
    // Fixture controls of the background build: a step that fails, a delay
    // before each step (so that fixtures act mid-build) and the
    // present-thread executor (a single-threaded D3D11 device's).
    struct build_test_hooks {
      const char *fail_step = nullptr;
      unsigned step_delay_ms = 0;
      bool present_thread = false;
    };
    static void set_build_test_hooks(const build_test_hooks &hooks);
    // Builds started by this process, and the jobs still registered: builds
    // running, or ready and not yet adopted, and retired renderers being
    // released.
    static unsigned builds_started();
    static unsigned builds_in_flight();
    // The thread that released a renderer's GPU objects last (0: none since
    // the hooks were set).
    static unsigned long last_release_thread();
    bool building() const { return building_ != nullptr; }
    // The current renderer prepared automatic UI detection, the adaptive
    // probe and (where supported) the PQ pack before its first render.
    bool first_render_prepared() const;
    // The full-size side-by-side images it holds (output()), one per export
    // transfer.
    unsigned side_by_side_images() const;
    bool last_detection_used_compact_tiles() const;
    // The configured renderer's eye limiter (SUNSHINE_EYE_LIMITER), on until
    // turned off here, for this renderer only (a configure that builds
    // another starts with it on). Off, conditioning builds no eye field
    // (diagnostics().eye_field stays empty) and the pack warps both eyes with
    // the symmetric scene field, as the frozen SunshineGame3D.fx does: the
    // native runtime tests' scene-field parity render. The shader is
    // unchanged; false without a configured renderer.
    bool set_eye_limiter(bool enabled);
#endif
    static std::string_view shader_source();
    std::string_view active_shader_source() const;
    // The first capability marker the renderer requires that this shader
    // source does not declare (empty when it declares all of them, as the
    // embedded shader does). configure refuses a source override without one,
    // such as the embedded shader of a Dump 3D package from an older add-on.
    static std::string_view missing_shader_marker(std::string_view source);
    // Mode-5 live adaptation uses caller-owned source identity only. Omitting
    // adaptive freezes the submitted fraction for deterministic replay.
    // defer_pack leaves the final SBS pack owed until a consumer calls pack(),
    // into an export slot or output(). An unconsumed pack is never recorded, and
    // output() then keeps an earlier image. Detection and every CPU decision
    // happen here; the depth conditioning only the pack, a dump or the
    // adaptive probe read is owed with the pack (recorded here for a probe
    // frame or without defer_pack, in full), and an owed pack that shows the
    // source mono records none unless Dump 3D is armed. A Present's owed work
    // is dropped by the next render or begin_present.
    bool render(reshade::api::command_list *commands, const render_frame_input &input, bool defer_pack = false);
    // Records the owed pack. A null target writes output(); an export target
    // receives the SBS image directly, avoiding a full-frame copy. False
    // records nothing. Views of export targets are cached for one export
    // generation only.
    bool pack(reshade::api::command_list *commands, reshade::api::resource export_target = {},
      std::uint64_t export_generation = 0);
    // Drops the cached view of an export target. A D3D11 view holds its
    // texture, so a released export ring drops its slots' views first. RTV
    // descriptors are consumed when commands are recorded: no GPU wait.
    void release_export_view(reshade::api::resource export_target);
    // A candidate slot's private copy, lazily allocated at the current extent
    // and the input's typed format (a format change reallocates it once the
    // renderer is idle); copies never reinterpret a different format. The
    // renderer queue reads only the explicitly selected mask channel.
    reshade::api::resource ui_candidate(unsigned slot, reshade::api::format format);
    reshade::api::resource_view ui_candidate_view(unsigned slot) const;
    // Direct binding (docs/reshade-sbs.md, direct candidate binding): a
    // candidate the caller keeps readable and unwritten through this
    // Present's last read (a leased Streamline snapshot, a live UI layer
    // copy), bound as is, recording no copy. resource is the view's texture:
    // a leased snapshot's view is a raw descriptor that
    // device::get_resource_from_view cannot resolve. Returns the view, or
    // nothing (the caller then copies). Cleared at begin_present.
    reshade::api::resource_view bind_ui_candidate(unsigned slot, std::uint64_t capture_id,
      reshade::api::resource_view view, reshade::api::resource resource);
    // The same for a leased Streamline snapshot (D3D12 only): the renderer
    // describes it itself, a typed DXGI view_format of its storage, in an
    // original-device descriptor that push_descriptors can copy.
    reshade::api::resource_view bind_ui_snapshot(unsigned slot, std::uint64_t capture_id,
      reshade::api::resource resource, std::uint32_t view_format);
    // The completion fence of this renderer's submissions, and the value of
    // its next signal claimed by a reader of a resource this Present bound or
    // copied (ui_layer::bound): a resource read by work recorded so far is
    // free once the fence reaches it. The claim makes the current Present's
    // finish_present (or, for a Present that missed it, the next one) send
    // that signal even when nothing rendered, so the reader never waits for a
    // later rendered Present, nor for ever once this renderer is released
    // (0 without a renderer).
    reshade::api::fence completion_fence() const;
    std::uint64_t claim_completion_value();
    // The copy callback takes the destination texture (resting in the
    // shader-resource state) and records the copy. The caller must first admit
    // a current capture: repeated presentations of that immutable capture
    // reuse the private texture in renderer queue order, and a failed
    // replacement never leaves the old identity marked as copied.
    template<class Copy>
    reshade::api::resource_view prepare_ui_candidate(unsigned slot, std::uint64_t capture_id, Copy &&copy,
        reshade::api::format format) {
      if (slot >= ui_candidate_captures_.size() || !capture_id) return {};
      const auto destination = ui_candidate(slot, format);
      if (!destination.handle) return {};
      if (ui_candidate_captures_[slot] != capture_id) {
        ui_candidate_captures_[slot] = 0;
        if (!std::forward<Copy>(copy)(destination)) return {};
        ui_candidate_captures_[slot] = capture_id;
      }
      return ui_candidate_view(slot);
    }
    // The renderer's own side-by-side image of the current export transfer.
    // Null until a pack without an export target first needs it.
    reshade::api::resource output() const;
    // What every pack writes, output() or an export target.
    reshade::api::format output_format() const;
    // The export transfer (docs/reshade-sbs.md, PQ wire transfer): true packs
    // an HDR source as 10-bit PQ code values (Rec.2020, ST 2084, encoded as
    // the host's scRGBTo2100PQ of the FP16 eye) into an R10G10B10A2_UNORM
    // target, output() included; false packs FP16 scRGB. HDR10 and native
    // scRGB swapchains support it; returns the transfer now in effect.
    bool set_pq_output(bool pq);
    bool pq_output() const;
    bool pq_output_supported() const;
    diagnostic_resources diagnostics() const;
    render_parameters consumed_parameters() const;
    bool consumed_source_alpha_ui() const;
    ui_mask_channel consumed_ui_channel() const;
    // Process-owned toggle decision, independent of current FG input eligibility.
    // The caller keeps automatic->session alive for this render; the renderer
    // owns only bounded GPU observation storage, never the detection deadline.
    alpha_auto_decision consumed_alpha_auto() const;
    ui_detection_snapshot consumed_detection() const;
    // Whether a detection now may take the next status sample.
    bool detection_sample_due(std::uint64_t now_ms) const;
    alpha_probe_counters alpha_probe_activity() const;
    // Value copy: policy evidence for the fraction consumed by this render.
    // Explicit mode-5 replay reports the supplied fraction with status frozen.
    ui_adaptive::decision consumed_ui_adaptive() const;
    // Recorded conflict probes, independent of readback acceptance or scope.
    std::uint64_t ui_probe_submissions() const;
    // Submitted bits. Display-fraction mode freezes the resolved fraction in
    // the inverse_depth word.
    ui_plane_parameters consumed_ui_plane() const;
    reshade::api::resource_view native_rtv(reshade::api::resource backbuffer);
    // Also bracket capture's D3D11 unbinds, not only our draw calls. D3D12
    // records to ReShade's dedicated immediate list and needs no app-state swap.
    void begin_frame_state();
    void end_frame_state();
    // A new presentation begins. Work recorded for a Present that never reached
    // finish_present stays unsignaled until the next signal covers it, so this
    // presentation can render while resource replacement remains blocked. It
    // also numbers Presents for colors retained for late HUD-less pairing.
    void begin_present();
    void finish_present();
    // Marks the start of this presentation's input work for the GPU profile.
    void begin_gpu_profile(reshade::api::command_list *commands);
    // Completed-frame GPU stage times since the last call; resets the window.
    // No CPU wait: frames still in flight are reported by a later call.
    bool take_gpu_timing(gpu_timing &out);
    // ReShade's destroy_effect_runtime follows its GPU drain. No extra wait.
    // A claimed completion value still owed (its Present missed
    // finish_present) is first signalled from the CPU on D3D12, the drain
    // having finished every read it covers.
    void reset_after_runtime_drain();
    // The same, for a runtime reset that may be a swapchain resize (an SDR and
    // HDR toggle): the renderer, its cached one and any background build are
    // kept for the runtime's reinitialisation (reset_after_runtime_drain
    // cancels a build); only the views of the swapchain's back buffers go.
    // The next configure starts the decision state as a new renderer would.
    void park_after_runtime_drain();
    // The device of the current renderer, else of its cached one, else of
    // its background build (nullptr before the first configure).
    reshade::api::device *device() const;
    // Recorded conditioning since configure: recorded in full, skipped for a
    // pack that shows the source mono, and recorded with the depth candidate
    // and vertical field kept from the last one (an exact repeat of its
    // depth view, nonzero depth identity and parameters), of which those that
    // also kept the final field (field_memo: no horizontal or UI pin pass;
    // the same UI words and an unchanged applied mask).
    struct conditioning_counters {
      std::uint64_t recorded = 0, mono = 0, memo = 0, field_memo = 0;
    };
    conditioning_counters conditioning_activity() const;
  private:
    struct impl;
    // A renderer's GPU objects being built off the present thread
    // (configure), shared with its pool task and the process registry.
    struct build_job;
    // The configuration a renderer serves.
    struct build_key {
      reshade::api::device *device = nullptr;
      std::uint32_t width = 0, height = 0, color = 0;
      reshade::api::format format = reshade::api::format::unknown;
      bool operator==(const build_key &other) const {
        return device == other.device && width == other.width && height == other.height && color == other.color &&
          format == other.format;
      }
    };
    std::unique_ptr<impl> cancel_build();
    static void discard(std::unique_ptr<impl> value);
    std::unique_ptr<impl> data_;
    // The renderer of the previous colour transfer (SDR and HDR toggles),
    // reused on a toggle back and released once idle for cached_idle_ms.
    std::unique_ptr<impl> cached_;
    std::uint64_t cached_since_ = 0;
    static constexpr std::uint64_t cached_idle_ms = 60000;
    std::array<std::uint64_t, 5> ui_candidate_captures_{};
    // The background build for the latest requested configuration, until
    // adopted, failed or no longer wanted.
    std::shared_ptr<build_job> building_;
    // The configuration whose background build failed: not retried until
    // another is requested or the runtime resets.
    build_key failed_key_;
    bool build_failed_ = false;
    bool preparing_ = false;
    bool resume_pending_ = false;
  };
}
