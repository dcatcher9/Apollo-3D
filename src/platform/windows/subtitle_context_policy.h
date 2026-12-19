/**
 * @file src/platform/windows/subtitle_context_policy.h
 * @brief Pure subtitle admission from current foreground and browser geometry.
 */
#pragma once

#include "foreground_window_region.h"
#include "video_dom_client.h"
#include "src/host_subtitle_context.h"

namespace platf::subtitle_context_policy {
  // These facts also supply transition diagnostics; evaluation performs no provider I/O.
  struct evaluation_t {
    models::host_subtitle_context::key_t browser_key;
    bool foreground_usable = false;
    bool foreground_target_usable = false;
    bool browser_identity_matches = false;
    bool browser_usable = false;
    std::optional<video_dom::mapping_result_t> browser_mapping;
    bool fullscreen_check_evaluated = false;
    bool fullscreen_match = false;
    bool registered_player_candidate = false;
    bool retained_for_interactive_move_size = false;
    bool retained_for_browser_geometry = false;
    bool retained_for_buffering = false;
  };

  [[nodiscard]] inline models::host_subtitle_context::key_t browser_context(
    const video_dom::snapshot_t &browser
  ) noexcept {
    return {models::host_subtitle_context::kind_e::browser_video, browser.window, browser.process_id,
      browser.document_id, browser.subtitle_video_id(), browser.media_id ? browser.video_id : 0,
      browser.media_valid_since};
  }

  [[nodiscard]] inline evaluation_t evaluate(
    const foreground_window::snapshot_t *foreground,
    const bool foreground_region_present,
    const foreground_window::mapping_result_t &foreground_mapping,
    const video_dom::snapshot_t *browser,
    const std::uint64_t browser_authority_epoch,
    const video_dom::rect_t capture_desktop_rect,
    const std::uint32_t source_width,
    const std::uint32_t source_height,
    const std::optional<std::chrono::steady_clock::time_point> &content_timestamp,
    const std::chrono::steady_clock::time_point now,
    const models::host_subtitle_context::key_t previous_context = {}
  ) noexcept {
    evaluation_t result;
    if (foreground && foreground->status == foreground_window::status_e::interactive_move_size) {
      // Native sampling rechecks this root/PID after observing USER32's modal loop. It carries
      // no monitor, rectangle, generation or content causality, so it may retain an already
      // admitted semantic identity for suppression only; it can never admit a new context.
      const bool same_fresh_root = foreground->window != 0u && foreground->process_id != 0u &&
        foreground->window == previous_context.window && foreground->process_id == previous_context.process_id &&
        now >= foreground->observed_at && now - foreground->observed_at <= std::chrono::milliseconds {250};
      if (!same_fresh_root) {
        return result;
      }
      using models::host_subtitle_context::kind_e;
      if (models::host_subtitle_context::is_native_kind(previous_context.kind)) {
        // The caller still rechecks current registration or the owner's foreground-app switch
        // before retaining this candidate.
        result.registered_player_candidate = true;
        result.retained_for_interactive_move_size = true;
      } else if (previous_context.kind == kind_e::browser_video) {
        // The browser geometry epoch is deliberately withdrawn during the modal loop. It
        // cannot authorize this route: only the independently fresh semantic heartbeat may
        // retain permission to suppress, without mapping its rectangle to captured pixels.
        result.browser_identity_matches = browser && browser_context(*browser) == previous_context;
        result.browser_usable = result.browser_identity_matches && !browser->buffering && video_dom::usable(
          *browser, now, std::chrono::milliseconds {2500});
        if (result.browser_usable) {
          result.browser_key = previous_context;
          result.retained_for_interactive_move_size = true;
        }
      }
      return result;
    }
    result.foreground_usable = foreground && foreground_window::usable_for_content(
                                               *foreground,
                                               content_timestamp,
                                               now,
                                               std::chrono::milliseconds {250}
                                             );
    const bool matching_browser = result.foreground_usable && browser && browser_authority_epoch != 0u &&
                                  browser->window == foreground->window && browser->process_id == foreground->process_id;
    // The capture owner validates target extent, handle and orientation before returning monitor
    // mismatch. A spanning browser can belong mostly to another monitor while its independently
    // mapped semantic video fits this output. Native/generic authority still requires its monitor.
    // Invalid targets, unsupported orientation and failed GetDesc never reach this exception.
    result.foreground_target_usable =
      foreground_mapping.status == foreground_window::mapping_status_e::ok ||
      foreground_mapping.status == foreground_window::mapping_status_e::partially_outside_capture ||
      (matching_browser && foreground_mapping.status == foreground_window::mapping_status_e::monitor_mismatch);
    if (!result.foreground_usable || !result.foreground_target_usable) {
      return result;
    }

    result.browser_identity_matches = matching_browser;
    // A native candidate (registered player or owner-enabled foreground app) retains the
    // whole-client ROI requirement. A browser instead
    // supplies its independently authenticated video rectangle, which may fit a partially visible
    // client. Failed browser evidence must not fall through to native-player classification.
    result.registered_player_candidate = foreground_region_present &&
                                         foreground_mapping.status == foreground_window::mapping_status_e::ok && !result.browser_identity_matches;
    if (!result.browser_identity_matches) {
      return result;
    }
    result.browser_usable = video_dom::detail::usable_for_content(
      *browser,
      content_timestamp,
      now,
      std::chrono::milliseconds {2500}
    );
    const auto candidate = browser_context(*browser);
    // The extension can publish a scroll before capture delivers the matching pixels.
    // Only an already admitted, uninterrupted clip may bridge this ordering gap.
    // IA2 does not independently identify the clip within a player.
    const bool awaiting_geometry = !result.browser_usable && browser->media_id.value_or(0) > 0 &&
      candidate == previous_context && content_timestamp && *content_timestamp < browser->geometry_valid_since &&
      browser->geometry_valid_since <= browser->received_at && video_dom::usable(*browser, now);
    if (!result.browser_usable && !awaiting_geometry) {
      return result;
    }

    const auto mapped = video_dom::map_screen_rect_to_capture(
      browser->screen_rect, capture_desktop_rect, source_width, source_height,
      video_dom::rotation_e::identity);
    // Validate the new bounds even during a gap, but expose a projection only for
    // pixels that can actually belong to those bounds.
    if (result.browser_usable) {
      result.browser_mapping = mapped;
    }
    if (mapped) {
      result.fullscreen_check_evaluated = true;
      result.fullscreen_match = browser->status != video_dom::status_e::ok_fullscreen ||
        (mapped.capture_pixels.left == 0 && mapped.capture_pixels.top == 0 &&
         mapped.capture_pixels.right == source_width && mapped.capture_pixels.bottom == source_height);
    }
    // Keep the mapped player for depth, but a previous clip's captured pixels
    // may never acquire text permission from the new clip's ready event.
    const bool media_ready = !browser->media_id ||
      (*browser->media_id > 0 && content_timestamp && browser->media_valid_since.time_since_epoch().count() &&
       *content_timestamp >= browser->media_valid_since);
    const bool awaiting_data = browser->buffering || (content_timestamp && *content_timestamp < browser->resumed_at);
    if (mapped && result.fullscreen_match && media_ready && (!awaiting_data || candidate == previous_context)) {
      // The live geometry epoch remains an admission prerequisite above. Only semantic video
      // identity belongs to the context key; exact positioned authority stays with each slot.
      result.browser_key = candidate;
      result.retained_for_browser_geometry = awaiting_geometry && !awaiting_data;
      result.retained_for_buffering = awaiting_data;
    }
    return result;
  }
}  // namespace platf::subtitle_context_policy
