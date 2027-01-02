#pragma once

#include "tools/video_dom_probe/probe_logic.h"
#include <array>
#include <charconv>

namespace video_dom_probe::extension {
  inline constexpr wchar_t receiver_class[] = L"Sunshine3D.VideoGeometry.1";
  inline constexpr std::uintptr_t message_id = 0x53425631;
  // A V4/V6 continuation must not become a new binding if the window happens
  // to gain focus between its browser-side check and native delivery.
  inline constexpr std::uintptr_t continuation_message_id = 0x53425632;
  inline constexpr std::size_t max_videos = 16;
  inline constexpr std::size_t max_frames = 16;
  inline constexpr std::array<std::string_view, 6> media_causes {"legacy", "initial", "load", "route", "source", "buffering"};
  inline constexpr std::size_t max_bytes = 2048;
  inline constexpr std::uint64_t lifetime_ms = 800;
  inline constexpr std::uint32_t no_visible_player = 5;
  inline constexpr std::uint64_t suspension_ms = 4000;
  inline constexpr long limit = 65536;
  // V5/V6 reserve this exact value for a poster or fully clipped/covered video.
  // Earlier bridges reject it as an invalid rectangle. Zero remains unknown.
  inline constexpr rect_t empty_picture {-1, -1, -1, -1};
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
    // Keep the old WM_COPYDATA prefix intact. A zero rectangle means the
    // browser could not establish a separate picture within this player.
    std::array<rect_t, max_videos> pictures {};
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
      const auto &picture = p.pictures[i];
      if (picture != rect_t {}) {
        if (!cause || media < 0) return false;
        if (picture != empty_picture && (!media || !rect_valid(picture) || !rect_contains(visible, picture))) return false;
      }
      for (std::size_t j = 0; j < i; ++j) {
        if (id == p.elements[j].id) return false;
      }
    }
    return true;
  }

  // Each bridge belongs to one browser process, which can own several top-level
  // windows. A heartbeat cannot move an established document to a sibling HWND
  // even if focus changes between the worker's check and native delivery.
  struct window_binding_t {
    long document {};
    std::uintptr_t window {};
    std::uint64_t suspended_until {};

    void expire(std::uint64_t now_ms) {
      if (suspended_until && now_ms >= suspended_until) *this = {};
    }

    bool release(packet_t &packet) {
      // The worker may withdraw a candidate while acceptance is in flight.
      // It must never clear the document that actually owns the bridge.
      if (packet.document && packet.document != document) return false;
      if (packet.release_reason == no_visible_player && window && document > 0 && !suspended_until) {
        packet.window = window;
        packet.document = document;
        suspended_until = packet.sent_ms + suspension_ms;
      } else {
        *this = {};
      }
      return true;
    }

    std::uintptr_t target(long id, bool continuation, std::uintptr_t foreground) const {
      if (continuation) return document == id ? window : 0u;
      if (document == id && foreground != window) return 0u;
      return foreground;
    }
  };

  inline bool binding_alive(const packet_t &previous, std::uint64_t now_ms) {
    const auto age = now_ms - previous.sent_ms;
    return previous.count ? age <= lifetime_ms :
      previous.release_reason == no_visible_player && age < suspension_ms;
  }

  // Focus grants a new binding. Without it, only the same live document
  // from the same bridge may refresh a live or briefly suspended binding.
  inline bool accepts_window(const packet_t &previous, const packet_t &incoming,
                             std::uintptr_t foreground, std::uint64_t now_ms, bool same_epoch) {
    return incoming.window && (incoming.window == foreground ||
      (same_epoch && binding_alive(previous, now_ms) && previous.window == incoming.window && previous.pid == incoming.pid &&
       previous.document == incoming.document && previous.bridge == incoming.bridge &&
       incoming.sent_ms >= previous.sent_ms));
  }

  // A release always drops every rectangle. Only a live selection can
  // suspend its identity. A repeated release cannot renew the deadline.
  inline packet_t released_packet(const packet_t &previous, const packet_t &incoming,
                                  std::uint64_t now_ms, bool same_epoch) {
    packet_t result {};
    result.bridge = incoming.bridge;
    result.pid = incoming.pid;
    result.sent_ms = incoming.sent_ms;
    result.release_reason = incoming.release_reason;
    if (incoming.release_reason == no_visible_player && previous.count &&
        accepts_window(previous, incoming, 0u, now_ms, same_epoch)) {
      result.window = incoming.window;
      result.document = incoming.document;
    }
    return result;
  }

  inline std::optional<packet_t> decode(std::string_view line, std::int64_t now_ms, bool *continuation = nullptr,
                                        std::int64_t *reported_ms = nullptr) {
    if (continuation) *continuation = false;
    if (line.size() > max_bytes || line.size() < 3 || line.front() != '[' || line.back() != ']') return {};
    line.remove_prefix(1);
    line.remove_suffix(1);
    std::array<std::int64_t, 6 + max_videos * 15 + max_frames * 4> fields {};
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
    if (fields[0] < 1 || fields[0] > 6 || fields[1] <= 0 || fields[1] > now_ms || now_ms - fields[1] > 300) return {};
    packet_t p {};
    if (fields[0] >= 4 && fields[2] == 0) return {};
    if (n == 3 && fields[2] == 0) return p;
    if ((n == 4 || (n == 5 && fields[0] == 3 && fields[4] > 0)) &&
        fields[0] >= 2 && fields[2] == 0 && fields[3] > 0 &&
        fields[3] < static_cast<std::int64_t>(release_reasons.size())) {
      p.release_reason = static_cast<std::uint32_t>(fields[3]);
      if (n == 5) p.document = static_cast<long>(fields[4]);
      return p;
    }
    // V3/V4 carry eleven integers per player and four per visible iframe.
    // V5/V6 append a picture rectangle to each player, keeping the same
    // focused vs. continuation distinction. Releases still use V3.
    const bool layout = fields[0] >= 3;
    const bool with_picture = fields[0] >= 5;
    const std::size_t stride = with_picture ? 15 : layout ? 11 : fields[0] == 2 ? 6 : 5;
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
      const auto box = i + (layout ? 3u : static_cast<std::size_t>(fields[0]));
      if (fields[0] != 1 && number(i + 1) < 0) return {};
      if (layout && number(i + 2) <= 0) return {};
      if (with_picture) p.pictures[p.count] = rect(box + 8);
      p.elements[p.count++] = {number(i), rect(box), fields[0] == 1 ? -1L : number(i + 1),
                               rect(layout ? box + 4 : box), layout ? number(i + 2) : 0L};
    }
    for (std::size_t i = end; i < n; i += 4) {
      p.frames[p.frame_count++] = rect(i);
    }
    if (!valid(p)) return {};
    if (continuation) *continuation = fields[0] == 4 || fields[0] == 6;
    if (reported_ms) *reported_ms = fields[1];
    return p;
  }

  struct selected_t {
    long id;
    rect_t rect;
    bool fullscreen;
    long media_id;
    std::string_view cause;
    bool clipped;
    rect_t picture {};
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

  inline bool valid_layout(const packet_t &p, rect_t client, rect_t viewport) {
    return valid(p) && viewport_matches(p, viewport) && rect_contains_with_tolerance(client, viewport, 1) &&
           viewport.left >= -1000000 && viewport.top >= -1000000 &&
           viewport.right <= 1000000 && viewport.bottom <= 1000000;
  }

  inline rect_t screen_rect(rect_t viewport, rect_t box) {
    return {viewport.left + box.left, viewport.top + box.top,
            viewport.left + box.right, viewport.top + box.bottom};
  }

  // A competing iframe or tied candidates require an accessibility walk.
  // Its own player may qualify, but it cannot restore a known empty player
  // from the same window. IA2 can omit the CSS ancestor clip.
  inline bool reported_frame_contains(const packet_t &p, rect_t client, rect_t viewport, rect_t candidate) {
    // Browser tokens and IA2 IDs are unrelated. A nested IA2 document and
    // an independently reported iframe together distinguish a replacement
    // at the same coordinates, including an exact fullscreen overlap.
    for (std::size_t i = 0; i < p.frame_count; ++i) {
      const auto frame = screen_rect(viewport, p.frames[i]);
      if (credible_video_extent(frame, client) && rect_contains_with_tolerance(frame, candidate, 1)) return true;
    }
    return false;
  }

  inline bool matches_player_bounds(const element_t &element, rect_t client, rect_t viewport, rect_t candidate) {
    const auto matches = [&](rect_t box) {
      const auto visible = windowed_video_viewport(client, viewport, screen_rect(viewport, box));
      return visible && rect_contains_with_tolerance(*visible, candidate, 1) &&
             rect_contains_with_tolerance(candidate, *visible, 1);
    };
    return matches(element.visible) || matches(element.rect);
  }

  inline bool matches_empty_player(const packet_t &p, rect_t client, rect_t viewport, rect_t candidate,
                                   bool embedded_document = false) {
    if (!valid_layout(p, client, viewport) ||
        (embedded_document && reported_frame_contains(p, client, viewport, candidate))) return false;
    for (std::size_t i = 0; i < p.count; ++i) {
      if (p.pictures[i] == empty_picture && matches_player_bounds(p.elements[i], client, viewport, candidate)) return true;
    }
    return false;
  }

  // Keep a hidden player in the ordinary ranking so a smaller advert cannot
  // replace it. Resolve a tie only for a verified embedded replacement.
  template<class Candidates>
  void resolve_embedded_replacement(const packet_t &p, rect_t client, rect_t viewport, Candidates &candidates) {
    if (!valid_layout(p, client, viewport)) return;
    for (std::size_t i = 0; i < p.count; ++i) {
      if (p.pictures[i] != empty_picture) continue;
      const auto matches = [&](const auto &c) {
        return matches_player_bounds(p.elements[i], client, viewport, c.geometry.visible_rect);
      };
      if (!std::ranges::any_of(candidates, [&](const auto &c) {
            return c.path.embedded_document && c.geometry.available && matches(c) &&
                   reported_frame_contains(p, client, viewport, c.geometry.visible_rect);
          })) continue;
      for (auto &c : candidates) {
        if (c.path.embedded_document || !matches(c)) continue;
        c.geometry.available = c.geometry.fullscreen_available = false;
      }
    }
  }

  inline std::optional<selected_t> select(const packet_t &p, rect_t client, rect_t viewport, bool full_monitor,
                                          selection_detail_t *detail = nullptr) {
    if (detail) *detail = {};
    if (!valid_layout(p, client, viewport)) return {};
    std::array<video_candidate_t, max_videos> candidates {};
    const auto screen = [&](rect_t box) { return screen_rect(viewport, box); };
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
    // Only after ranking, apply the verified renderer origin and final clip.
    // A known picture can also disappear in the viewport's rounding tolerance.
    std::optional<rect_t> picture;
    const bool known = rect && selection.index && p.pictures[*selection.index] != rect_t {};
    if (known && p.pictures[*selection.index] != empty_picture) {
      picture = rect_intersection(*rect, screen(p.pictures[*selection.index]));
    }
    if (!rect || !selection.index || (known && !picture)) {
      if (detail) {
        const auto rejected = known ? selection.index :
                              selection.clipped_winner ? selection.clipped_winner : selection.undersized_winner;
        if (rejected) {
          detail->reason = known ? "empty-picture" : selection.clipped_winner ? "clipped-strip" : "below-minimum-area";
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
    const bool fullscreen = selection.reason == selection_reason_e::fullscreen;
    return selected_t {element.id, *rect, fullscreen, element.media_id, media_causes[element.cause],
                       !fullscreen && !rect_contains_with_tolerance(*rect, winner.element_rect, 1),
                       picture.value_or(rect_t {})};
  }
}  // namespace video_dom_probe::extension
