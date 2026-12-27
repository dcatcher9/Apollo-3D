// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

// Optional, independent of the streaming SBS ABI. One immutable diagnostic batch may
// be outstanding. Publish request_id/response_id/released_id with Interlocked operations.
namespace game3d_debug {
  inline constexpr std::uint64_t magic = 0x31504D5544334753ULL;
  inline constexpr std::uint32_t version = 4;
  inline constexpr wchar_t mapping_prefix[] = L"Local\\Sunshine3D.ReShade.Dump.";
  inline constexpr std::uint32_t max_textures = 40;
  inline constexpr std::uint32_t max_json_bytes = 1024 * 1024;
  inline constexpr std::uint32_t max_dimension = 16384;
  inline constexpr std::uint64_t max_capture_bytes = 768ULL * 1024 * 1024;
  // Out-of-band reporting survives even an already-full primary JSON envelope.
  inline constexpr std::uint32_t optional_metadata_omitted = 1u;

  enum class status : std::uint32_t {
    complete = 1,
    unavailable = 2,
    failed = 3
  };
  enum class artifact : std::uint32_t {
    source_color = 1,
    raw_depth = 2,
    candidate = 3,
    vertical_majorant = 4,
    vertical_field = 5,
    final_field = 6,
    sbs = 7,
    linear_color = 8,
    // Exact RGBA input consumed for UI alpha; optional IDs are in the resource catalog.
    ui_source_color = 33,
    // Optional: output-resolution targets the game cleared to transparent black,
    // copied before a clear. Candidate offscreen UI layers, not verified UI.
    ui_layer_0 = 40,
    ui_layer_1 = 41,
    ui_layer_2 = 42,
    // 43-45 (retained_present_1, retained_present_2 and ui_layer_detected,
    // fix 3's pre-UI change-set artifacts, removed by user decision) are
    // reserved and never reused; a host drops them as unknown optional IDs.
  };
  // The primary artifacts, which every package carries or lists as not captured, and the kind
  // (file stem) each is written as: the one list the host's dump and preview and the offline
  // tools read. Every other id is optional: the UI resource catalog
  // (game3d_debug_ui_resources.h) and the UI layer candidates below.
  struct primary_artifact_t {
    artifact id;
    const char *kind;
  };

  inline constexpr primary_artifact_t primary_artifacts[] {
    {artifact::source_color, "source_color"},
    {artifact::raw_depth, "raw_depth"},
    {artifact::candidate, "candidate"},
    {artifact::vertical_majorant, "vertical_majorant"},
    {artifact::vertical_field, "vertical_field"},
    {artifact::final_field, "final_field"},
    {artifact::sbs, "sbs"},
    {artifact::linear_color, "linear_color"},
    {artifact::ui_source_color, "ui_source_color"},
  };

  // A primary artifact's kind, or null for any other id.
  inline constexpr const char *primary_artifact_kind(artifact id) noexcept {
    for (const auto &primary : primary_artifacts) {
      if (primary.id == id) {
        return primary.kind;
      }
    }
    return nullptr;
  }

  // The primary artifact written as kind, if any.
  inline constexpr const primary_artifact_t *primary_artifact_named(std::string_view kind) noexcept {
    for (const auto &primary : primary_artifacts) {
      if (kind == primary.kind) {
        return &primary;
      }
    }
    return nullptr;
  }

  inline constexpr unsigned ui_layer_count = 3;
  inline constexpr const char *ui_layer_names[ui_layer_count] {"ui_layer_candidate_0", "ui_layer_candidate_1", "ui_layer_candidate_2"};
  inline constexpr bool ui_layer_artifact(unsigned id) noexcept {
    return id >= static_cast<unsigned>(artifact::ui_layer_0) && id < static_cast<unsigned>(artifact::ui_layer_0) + ui_layer_count;
  }
  inline constexpr const char *ui_layer_name(unsigned id) noexcept {
    return ui_layer_artifact(id) ? ui_layer_names[id - static_cast<unsigned>(artifact::ui_layer_0)] : nullptr;
  }

  struct texture_t {
    artifact kind {};
    std::uint32_t width = 0, height = 0, dxgi_format = 0;
    std::uint64_t handle = 0;
  };

  struct response_t {
    std::uint64_t consumer_nonce = 0;
    std::uint64_t capture_id = 0, capture_qpc = 0;
    std::uint64_t runtime_epoch = 0, export_generation = 0, export_sequence = 0;
    status result = status::failed;
    std::uint32_t texture_count = 0, json_bytes = 0, flags = 0;
    texture_t textures[max_textures] {};
  };

  struct alignas(64) shared_state_t {
    std::uint64_t signature = magic;
    std::uint32_t protocol_version = version, shared_bytes = sizeof(shared_state_t);
    std::uint32_t producer_pid = 0, consumer_pid = 0;
    std::uint64_t producer_creation_time = 0, consumer_creation_time = 0;
    std::uint64_t consumer_nonce = 0;
    // Consumer fills its identity, then publishes a fresh nonzero request_id.
    std::uint64_t request_id = 0;
    // Producer publishes only after ALL snapshot GPU writes have completed; no CPU wait.
    // Handles/JSON remain immutable until released_id acknowledges this response.
    std::uint64_t response_id = 0;
    // Consumer may release after opening and retaining every shared texture. Textures
    // are never overwritten/reused, so its COM references preserve in-flight copies.
    // Releasing before a response cancels that request; producer still retires GPU work safely.
    std::uint64_t released_id = 0;
    response_t response;
    char json[max_json_bytes] {};
  };

  static_assert(std::is_standard_layout_v<shared_state_t> && std::is_trivially_copyable_v<shared_state_t>);
  static_assert(offsetof(shared_state_t, request_id) % 8 == 0);
  static_assert(offsetof(shared_state_t, response_id) % 8 == 0);
  static_assert(offsetof(shared_state_t, released_id) % 8 == 0);
}  // namespace game3d_debug
