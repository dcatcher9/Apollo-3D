#pragma once

#include "tools/video_dom_probe/probe_logic.h"
#include <array>
#include <charconv>

namespace video_dom_probe::extension {
  inline constexpr wchar_t receiver_class[] = L"Sunshine3D.VideoGeometry.1";
  inline constexpr std::uintptr_t message_id = 0x53425631;
  inline constexpr std::size_t max_videos = 16;
  inline constexpr std::size_t max_frames = 16;
  inline constexpr std::array<std::string_view, 6> media_causes {"legacy", "initial", "load", "route", "source", "buffering"};
  inline constexpr std::size_t max_bytes = 2048;
  inline constexpr std::uint64_t lifetime_ms = 800;
  inline constexpr long limit = 65536;
  // Only a release can carry a diagnostic. Never log browser-supplied text.
  inline constexpr std::array<std::string_view, 11> release_reasons {
    "disconnected", "tab-change", "window-focus", "tab-closed", "document-hidden",
    "no-visible-player", "competing-iframe", "clipping", "pinch-zoom", "candidate-limit", "unready-player"
  };

  // Native messaging carries flat JSON integer arrays only. No arbitrary
  // strings, paths, commands, window handles or process IDs come from JS.
  struct element_t {
    long id;
    rect_t rect;
    long media_id = -1;  // Legacy report (-1), loading (0), or a ready clip.
    rect_t visible;  // Full element for legacy senders, otherwise clipped by CSS and viewport.
    long cause;
  };

  struct packet_t {
    std::uint64_t sent_ms;
    std::uintptr_t window;
    std::uint32_t pid;
    std::uint32_t bridge;
    long document;
    long width;
    long height;
    std::uint32_t count;
    std::array<element_t, max_videos> elements;
    std::uint32_t frame_count {};
    std::array<rect_t, max_frames> frames {};
    std::uint32_t release_reason {};
  };

  inline bool valid(const packet_t &p) {
    if (p.document <= 0 || p.width <= 0 || p.height <= 0 || p.width > limit || p.height > limit ||
        p.release_reason || p.count == 0 || p.count > max_videos || p.frame_count > max_frames) return false;
    const rect_t viewport {0, 0, p.width, p.height};
    for (std::size_t i = 0; i < p.frame_count; ++i) {
      if (!rect_valid(p.frames[i]) || !rect_contains(viewport, p.frames[i])) return false;
    }
    for (std::size_t i = 0; i < p.count; ++i) {
      const auto &[id, r, media, visible, cause] = p.elements[i];
      if (cause < 0 || cause >= static_cast<long>(media_causes.size()) ||
          (media_causes[cause] == "buffering" && media <= 0) ||
          (cause && !rect_contains(viewport, visible))) return false;
      if (id <= 0 || media < -1 || !rect_valid(r) || r.left < -limit || r.top < -limit ||
          r.right > limit || r.bottom > limit || !rect_valid(visible) || !rect_contains(r, visible)) return false;
      for (std::size_t j = 0; j < i; ++j) {
        if (id == p.elements[j].id) return false;
      }
    }
    return true;
  }

  inline std::optional<packet_t> decode(std::string_view line, std::int64_t now_ms) {
    if (line.size() > max_bytes || line.size() < 3 || line.front() != '[' || line.back() != ']') return {};
    line.remove_prefix(1);
    line.remove_suffix(1);
    std::array<std::int64_t, 6 + max_videos * 11 + max_frames * 4> fields {};
    std::size_t n = 0;
    while (!line.empty()) {
      if (n == fields.size()) return {};
      const auto [end, error] = std::from_chars(line.data(), line.data() + line.size(), fields[n]);
      if (error != std::errc {} || (n != 1 && (fields[n] < -2147483647 || fields[n] > 2147483647))) return {};
      ++n;
      line.remove_prefix(end - line.data());
      if (line.empty()) break;
      if (line.front() != ',' || line.size() == 1) return {};
      line.remove_prefix(1);
    }
    if (fields[0] < 1 || fields[0] > 3 || fields[1] <= 0 || fields[1] > now_ms || now_ms - fields[1] > 300) return {};
    packet_t p {};
    if (n == 3 && fields[2] == 0) return p;
    if (n == 4 && fields[0] >= 2 && fields[2] == 0 && fields[3] > 0 &&
        fields[3] < static_cast<std::int64_t>(release_reasons.size())) {
      p.release_reason = static_cast<std::uint32_t>(fields[3]);
      return p;
    }
    // V3 carries a video count, then eleven integers per player and four
    // per visible iframe. The latter are constraints, never video candidates.
    const bool layout = fields[0] == 3;
    const std::size_t stride = layout ? 11 : fields[0] == 2 ? 6 : 5;
    const std::size_t header = layout ? 6 : 5;
    if (n < header + stride) return {};
    if (layout && (fields[5] <= 0 || fields[5] > static_cast<std::int64_t>(max_videos))) return {};
    const std::size_t count = layout ? static_cast<std::size_t>(fields[5]) : (n - header) / stride;
    const auto end = header + count * stride;
    if (count > max_videos || end > n || (!layout && n != end) ||
        (n - end) % 4 || (n - end) / 4 > max_frames) return {};
    const auto number = [&](std::size_t i) { return static_cast<long>(fields[i]); };
    p.document = number(2);
    p.width = number(3);
    p.height = number(4);
    const auto rect = [&](std::size_t i) {
      return rect_t {number(i), number(i + 1), number(i + 2), number(i + 3)};
    };
    for (std::size_t i = header; i < end; i += stride) {
      const auto box = i + static_cast<std::size_t>(fields[0]);
      if (fields[0] != 1 && number(i + 1) < 0) return {};
      if (layout && number(i + 2) <= 0) return {};
      p.elements[p.count++] = {number(i), rect(box), fields[0] == 1 ? -1L : number(i + 1),
                               rect(layout ? box + 4 : box), layout ? number(i + 2) : 0L};
    }
    for (std::size_t i = end; i < n; i += 4) {
      p.frames[p.frame_count++] = rect(i);
    }
    if (!valid(p)) return {};
    return p;
  }

  struct selected_t {
    long id;
    rect_t rect;
    bool fullscreen;
    long media_id;
    std::string_view cause;
  };

  struct selection_detail_t {
    std::string_view reason {"validation-failed"};
    rect_t player {};
    rect_t visible {};
    rect_t frame {};
    rect_t overlap {};
    rect_t viewport {};
    rect_t client {};
    bool known_clipped_player {};
  };

  inline bool viewport_matches(const packet_t &p, rect_t viewport) {
    const auto w = static_cast<std::int64_t>(viewport.right) - viewport.left;
    const auto h = static_cast<std::int64_t>(viewport.bottom) - viewport.top;
    return rect_valid(viewport) && w >= p.width - 2 && w <= p.width + 2 &&
           h >= p.height - 2 && h <= p.height + 2;
  }

  // During fullscreen transitions a renderer child may still have its old
  // origin. Only the independently verified monitor-sized client can replace it.
  inline bool fullscreen_viewport(const packet_t &packet, rect_t client, bool full_monitor) {
    return full_monitor && viewport_matches(packet, client);
  }

  inline std::optional<selected_t> select(const packet_t &p, rect_t client, rect_t viewport, bool full_monitor,
                                          selection_detail_t *detail = nullptr) {
    if (detail) *detail = {};
    if (!valid(p) || !viewport_matches(p, viewport) || !rect_contains_with_tolerance(client, viewport, 1) ||
        viewport.left < -1000000 || viewport.top < -1000000 ||
        viewport.right > 1000000 || viewport.bottom > 1000000) return {};
    std::array<video_candidate_t, max_videos> candidates {};
    const auto screen = [&](rect_t box) {
      return rect_t {viewport.left + box.left, viewport.top + box.top,
                     viewport.left + box.right, viewport.top + box.bottom};
    };
    for (std::size_t i = 0; i < p.count; ++i) {
      // Rank using the original area. An ancestor clip must never turn a
      // smaller advert into the winner or allow a cropped fullscreen clone.
      const auto element = screen(p.elements[i].rect);
      const auto visible = windowed_video_viewport(client, viewport, screen(p.elements[i].visible));
      candidates[i] = {p.elements[i].id, element, visible.value_or(rect_t {}), visible.has_value(),
                       visible && *visible == element, credible_video_extent(element, client),
                       visible && rect_contains_with_tolerance(*visible, client, 1)};
    }
    const std::span<const video_candidate_t> videos {candidates.data(), p.count};
    const auto selection = select_authority_candidate(videos, client, 1, full_monitor);
    const auto rect = selection_authority_rect(videos, selection, client, 1);
    if (!rect || !selection.index) {
      if (detail) {
        const auto rejected = selection.clipped_winner ? selection.clipped_winner : selection.undersized_winner;
        if (rejected) {
          detail->reason = selection.clipped_winner ? "clipped-strip" : "below-minimum-area";
          detail->player = videos[*rejected].element_rect;
          detail->visible = videos[*rejected].visible_rect;
          // A known scrolled-out player is a valid negative observation.
          // Only search the tree if an embedded player could still qualify.
          detail->known_clipped_player = true;
          for (std::size_t i = 0; i < p.frame_count; ++i) {
            if (credible_video_extent(p.frames[i], client)) detail->known_clipped_player = false;
          }
        } else {
          detail->reason = selection.reason == selection_reason_e::ambiguous ? "ambiguous" : "no-candidate";
        }
      }
      return {};
    }
    const auto &winner = videos[*selection.index];
    for (std::size_t i = 0; i < p.frame_count; ++i) {
      const auto frame = windowed_video_viewport(client, viewport, screen(p.frames[i]));
      if (!frame || !credible_video_extent(*frame, client)) continue;
      // Rank against the full player, as for other video candidates. A
      // sidebar does not become the main player when the video scrolls.
      // Test the actual intersection, not the size of the whole iframe.
      const auto overlap = rect_intersection(*frame, *rect);
      if (rect_area(*frame) >= rect_area(winner.element_rect) ||
          (overlap && credible_video_extent(*overlap, client))) {
        if (detail) {
          detail->reason = "competing-iframe";
          detail->player = winner.element_rect;
          detail->visible = *rect;
          detail->frame = *frame;
          detail->overlap = overlap.value_or(rect_t {});
        }
        return {};
      }
    }
    const auto &element = p.elements[*selection.index];
    return selected_t {element.id, *rect, selection.reason == selection_reason_e::fullscreen,
                       element.media_id, media_causes[element.cause]};
  }
}  // namespace video_dom_probe::extension
