/**
 * Pure parsing, geometry, selection, and machine-acquisition policy for video-dom-info.
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace video_dom_probe {
  enum class census_checkpoint_e {
    continue_walk,
    service,
    exhausted,
  };

  // A large tree retains traversal progress while the scan thread services liveness and
  // independently retained authority. Neither a checkpoint nor elapsed time completes a census.
  [[nodiscard]] inline constexpr census_checkpoint_e census_checkpoint_policy(
    std::chrono::steady_clock::duration elapsed,
    std::chrono::steady_clock::duration since_service,
    std::size_t visited_nodes,
    std::size_t maximum_nodes,
    std::chrono::steady_clock::duration lifetime,
    std::chrono::steady_clock::duration service_interval
  ) noexcept {
    if (elapsed >= lifetime || visited_nodes >= maximum_nodes) {
      return census_checkpoint_e::exhausted;
    }
    return since_service >= service_interval ? census_checkpoint_e::service :
                                              census_checkpoint_e::continue_walk;
  }

  // A page replaces nodes while the census walks it: a player's clock is a new text node every
  // second, and its old one answers no query by the time the walk reaches it. Such a node is no
  // part of the tree any more, so the census reads its parent's children again instead of
  // failing. The bounds keep this fail-closed: a node its parent still lists and that still
  // answers nothing uses them up and then counts as the error it is.
  inline constexpr unsigned maximum_vanished_rewalks_per_parent = 4u;
  inline constexpr unsigned maximum_vanished_rewalks_per_census = 256u;
  inline constexpr std::chrono::milliseconds parent_settle_delay {50};
  [[nodiscard]] inline constexpr bool vanished_node_rewalk_allowed(
    unsigned parent_rewalks,
    unsigned census_rewalks
  ) noexcept {
    return parent_rewalks < maximum_vanished_rewalks_per_parent &&
           census_rewalks < maximum_vanished_rewalks_per_census;
  }

  // A complete census that stages a selection has chosen the video of its window. A selection
  // set aside for that window while the census ran is kept only when it is the video chosen:
  // any other would be staged again, and published, once the chosen one fails an exact refresh.
  [[nodiscard]] inline constexpr bool remembered_selection_survives_census(
    long remembered_document_id,
    long remembered_video_id,
    long staged_document_id,
    long staged_video_id
  ) noexcept {
    return remembered_document_id == staged_document_id && remembered_video_id == staged_video_id;
  }

  // A selection staged again from remembered objects must pass the next tick's exact refresh.
  // One that keeps failing it, on a page whose geometry never rests, is not staged again without
  // end: after this many attempts in a row the census takes over, as it did before.
  inline constexpr unsigned maximum_restages_without_establishing = 3u;
  [[nodiscard]] inline constexpr bool selection_worth_remembering(
    bool established_once,
    unsigned restages_without_establishing
  ) noexcept {
    return established_once && restages_without_establishing < maximum_restages_without_establishing;
  }

  // A player can briefly lose its bounds or accessibility state when loading
  // another clip. Retry only within the original uninterrupted foreground run.
  struct player_retry_t {
    using clock = std::chrono::steady_clock;
    std::uint64_t generation {};
    clock::time_point started {};
    unsigned attempts {};

    [[nodiscard]] bool current(std::uint64_t live_generation, clock::time_point now) const noexcept {
      return generation && generation == live_generation && now >= started &&
             now - started < std::chrono::seconds(2);
    }

    [[nodiscard]] bool begin(std::uint64_t live_generation, clock::time_point now) noexcept {
      if (!current(live_generation, now) || attempts >= 20u) {
        return false;
      }
      ++attempts;
      return true;
    }
  };

  // Whether a lineage, or one above it, was taken as having left the tree.
  template<typename Lineage>
  [[nodiscard]] bool under_gone_lineage(Lineage lineage) {
    for (; lineage; lineage = lineage->parent) {
      if (lineage->gone) {
        return true;
      }
    }
    return false;
  }

  // What the census does with a node one of whose steps failed.
  enum class vanished_node_e {
    drop,  // It is covered already: nothing more to read, and no error.
    read_parent_again,  // Its parent's children are read again and visited at once.
    settle_then_read_parent,  // Use the last permitted reread after a short pause.
    error,  // The census is incomplete.
  };

  struct vanished_node_t {
    bool has_parent {};  // The root has none.
    bool under_gone_ancestor {};  // Its parent, or a node above, was itself taken as gone.
    bool older_reading {};  // A later reading of its parent's children has replaced the one that listed it.
    bool reread_pending {};  // Its parent is already queued to have its children read again.
    unsigned parent_rewalks {};
    unsigned census_rewalks {};
    bool reread_failed {};  // The object whose children could not be reread is already in visited.
    bool settle_used {};
  };

  // A page tears a whole part down at once, and every node of it fails in turn. Only a node of
  // the latest reading of its parent has anything new to say, and only once per reading.
  [[nodiscard]] inline constexpr vanished_node_e vanished_node_policy(const vanished_node_t &node) noexcept {
    if (node.under_gone_ancestor) {
      return vanished_node_e::drop;
    }
    // A failed reread cannot be repaired by asking the grandparent for its children.
    // The original visit is still counted, so the walk would skip that entire subtree.
    if (!node.has_parent || node.reread_failed) {
      return vanished_node_e::error;
    }
    if (node.older_reading || node.reread_pending) {
      return vanished_node_e::drop;
    }
    if (!vanished_node_rewalk_allowed(node.parent_rewalks, node.census_rewalks)) {
      return vanished_node_e::error;
    }
    // A cold renderer can return the same busy document for four back-to-back reads.
    // Give it a little time only once per census, without adding another attempt.
    return !node.settle_used && node.parent_rewalks + 1u == maximum_vanished_rewalks_per_parent ?
             vanished_node_e::settle_then_read_parent : vanished_node_e::read_parent_again;
  }

  // Refresh may enter cross-process COM and deliver a foreground transition. Authenticate
  // again after it returns, immediately before publishing any tentative heartbeat record.
  template<typename Refresh, typename Validate, typename Publish>
  [[nodiscard]] bool service_census_checkpoint(Refresh refresh, Validate validate, Publish publish) {
    const auto tentative = refresh();
    if (!validate()) {
      return false;
    }
    publish(tentative);
    return true;
  }

  // A browser's tab strip belongs to the top-level window. In-page tab controls
  // and ordinary child visibility events must not interrupt an established video.
  enum class page_event_e {
    other,
    tab_selected,
    renderer_hidden,
  };

  [[nodiscard]] constexpr bool changes_page(
    page_event_e event, bool monitored_foreground, bool from_root, std::wstring_view window_class
  ) noexcept {
    return monitored_foreground &&
           ((event == page_event_e::tab_selected && from_root) ||
            (event == page_event_e::renderer_hidden && !from_root &&
             window_class == L"Chrome_RenderWidgetHostHWND"));
  }

  struct machine_event_generations_t {
    std::uint64_t foreground {};
    std::uint64_t object {};
  };

  struct machine_event_policy_t {
    bool discard_completed_scan {};
    bool invalidate_semantic_state {};
    bool request_follow_up_audit {};
  };

  // Object WinEvents are deliberately advisory: dynamic pages can continuously create,
  // relocate, or destroy unrelated accessible objects while a complete census is running.
  // Preserve an independently validated semantic observation and schedule another audit.
  // A foreground transition changes the authority boundary and must invalidate the result.
  [[nodiscard]] inline machine_event_policy_t machine_event_policy(
    machine_event_generations_t before,
    machine_event_generations_t after
  ) noexcept {
    if (after.foreground != before.foreground) {
      return {
        .discard_completed_scan = true,
        .invalidate_semantic_state = true,
        .request_follow_up_audit = true,
      };
    }

    return {
      .request_follow_up_audit = after.object != before.object,
    };
  }

  enum class cached_selection_phase_e {
    provisional,
    established,
  };

  struct cached_refresh_policy_t {
    bool retain_selection {};
    cached_selection_phase_e next_phase {cached_selection_phase_e::provisional};
    bool publish_ok {};
    bool request_follow_up_audit {};
  };

  // A complete census authorizes only a provisional selection. The following machine tick
  // must authenticate the retained document/video objects again before the selection becomes
  // externally authoritative. Unrelated object WinEvents remain advisory, matching established
  // cache behavior, while a foreground transition is always a hard authority-boundary veto.
  [[nodiscard]] inline cached_refresh_policy_t cached_refresh_policy(
    cached_selection_phase_e current_phase,
    bool exact_refresh_succeeded,
    machine_event_policy_t events
  ) noexcept {
    if (!exact_refresh_succeeded || events.discard_completed_scan ||
        events.invalidate_semantic_state) {
      return {
        .request_follow_up_audit = events.request_follow_up_audit,
      };
    }

    return {
      .retain_selection = true,
      .next_phase = current_phase == cached_selection_phase_e::provisional ?
                      cached_selection_phase_e::established : current_phase,
      .publish_ok = true,
      .request_follow_up_audit = events.request_follow_up_audit,
    };
  }

  enum class uncached_scan_outcome_e {
    warming_up,
    traversal_incomplete,
    provider_failure,
    accessibility_unavailable,
    other,
  };

  // Retry an interrupted tree walk promptly, but retain the deliberate long backoff after the
  // cold-accessibility limit so a Chromium provider without ExtendedProperties is not hammered.
  [[nodiscard]] inline constexpr std::chrono::milliseconds uncached_scan_retry_delay(
    uncached_scan_outcome_e outcome,
    bool already_retried = false
  ) noexcept {
    using namespace std::chrono_literals;
    switch (outcome) {
      case uncached_scan_outcome_e::provider_failure:
        return already_retried ? 1000ms : 100ms;
      case uncached_scan_outcome_e::warming_up:
      case uncached_scan_outcome_e::traversal_incomplete:
        return 1s;
      case uncached_scan_outcome_e::accessibility_unavailable:
      case uncached_scan_outcome_e::other:
        return 15s;
    }
    return 15s;
  }

  struct rect_t {
    long left {};
    long top {};
    long right {};
    long bottom {};

    [[nodiscard]] bool operator==(const rect_t &) const = default;
  };

  [[nodiscard]] inline bool rect_valid(const rect_t &rect) noexcept {
    return rect.right > rect.left && rect.bottom > rect.top;
  }

  // Hints from previously established pages. No retained browser objects or
  // render authority cross a tab switch. Child indices start at the live root.
  struct video_path_t {
    std::vector<long> children;
    std::size_t document_depth {};
    bool sole_windowed_player {};  // Established by a complete census only.
    bool embedded_document {};  // A document ancestor was observed above this player's document.
  };

  struct tab_hint_t {
    std::uintptr_t window {};
    std::uint32_t process {};
    long document {};
    long video {};
    rect_t client {};
    rect_t viewport {};
    bool fullscreen {};
    video_path_t path;
    std::chrono::steady_clock::time_point observed {};

    [[nodiscard]] bool matches(long live_document, long live_video, rect_t live_client,
                               rect_t live_viewport, bool live_fullscreen) const noexcept {
      return document == live_document && video == live_video && client == live_client &&
             viewport == live_viewport && fullscreen == live_fullscreen;
    }
  };

  class tab_history_t {
  public:
    // A complete negative census only disproves selections in the documents
    // it inspected. Other tabs in this same browser window may still be valid.
    void forget_documents(std::uintptr_t window, std::span<const long> documents) {
      std::erase_if(entries_, [&](const auto &entry) {
        return entry.window == window &&
               std::find(documents.begin(), documents.end(), entry.document) != documents.end();
      });
    }

    void remember(tab_hint_t hint) {
      forget_documents(hint.window, {&hint.document, 1});
      if (!hint.document || !hint.video || !hint.path.document_depth ||
          hint.path.document_depth >= hint.path.children.size()) {
        return;
      }
      if (entries_.size() == 4) {
        entries_.pop_back();
      }
      entries_.insert(entries_.begin(), std::move(hint));
    }

    template<typename TryPath>
    bool find(std::uintptr_t window, std::uint32_t process, long outgoing_document,
              const rect_t &client, std::chrono::steady_clock::time_point earliest, TryPath try_path) const {
      for (const auto &hint : entries_) {
        if (hint.window == window && hint.process == process && hint.document != outgoing_document &&
            hint.client == client && hint.observed >= earliest && try_path(hint)) {
          return true;
        }
      }
      return false;
    }

  private:
    std::vector<tab_hint_t> entries_;
  };

  // A scroll can remove the entire player from the accessibility tree. Keep
  // one address in that document for a short time. No COM object or video
  // rectangle survives, and it cannot be used on a tab or window switch.
  struct scroll_lookup_t {
    using clock = std::chrono::steady_clock;
    tab_hint_t hint;
    std::uint64_t generation {};
    clock::time_point expires {};
    clock::time_point next_attempt {};
    std::optional<std::uint64_t> last_activity;

    bool arm(const tab_hint_t &previous, std::uint64_t epoch, std::uint64_t activity_before_scan, clock::time_point now) {
      if (!previous.path.sole_windowed_player || previous.fullscreen) {
        *this = {};
        return false;
      }
      hint = previous;
      hint.viewport = {};
      generation = epoch;
      expires = now + std::chrono::seconds {5};
      next_attempt = now;
      last_activity = activity_before_scan;
      return true;
    }

    [[nodiscard]] bool active(std::uint64_t epoch, clock::time_point now) const noexcept {
      return hint.window && generation == epoch && now < expires;
    }

    // A live walk that sees another player must finish ranking the whole page.
    void observe_candidate(long document, long video) noexcept {
      if (!remembered_selection_survives_census(hint.document, hint.video, document, video)) *this = {};
    }

    [[nodiscard]] bool due(std::uint64_t epoch, std::uint64_t activity, clock::time_point now) {
      if (!active(epoch, now)) {
        *this = {};
        return false;
      }
      if (last_activity == activity || now < next_attempt) return false;
      last_activity = activity;
      next_attempt = now + std::chrono::milliseconds {200};
      return true;
    }

    [[nodiscard]] bool same_root(std::uintptr_t window, std::uint32_t pid, rect_t client) const noexcept {
      return hint.window && window == hint.window && pid == hint.process && client == hint.client;
    }

    [[nodiscard]] bool matches(long document, long video, rect_t client, rect_t viewport, bool fullscreen) const noexcept {
      return hint.window && !fullscreen && hint.document == document && hint.video == video &&
             hint.client == client && rect_valid(viewport);
    }
  };

  // Chromium reports S_FALSE for empty bounds. Only a settled subdocument can be
  // excluded this way. A busy placeholder may still become the active document.
  [[nodiscard]] inline constexpr bool empty_subdocument(
    bool nested, bool busy, bool reported_empty, long width, long height
  ) noexcept {
    return nested && !busy && reported_empty && width >= 0 && height >= 0 &&
           (width == 0 || height == 0);
  }

  [[nodiscard]] inline std::uint64_t rect_area(const rect_t &rect) noexcept {
    if (!rect_valid(rect)) {
      return 0;
    }
    const auto width = static_cast<std::uint64_t>(
      static_cast<std::int64_t>(rect.right) - static_cast<std::int64_t>(rect.left)
    );
    const auto height = static_cast<std::uint64_t>(
      static_cast<std::int64_t>(rect.bottom) - static_cast<std::int64_t>(rect.top)
    );
    return width * height;
  }

  [[nodiscard]] inline bool rect_contains(const rect_t &outer, const rect_t &inner) noexcept {
    return rect_valid(outer) && rect_valid(inner) &&
           inner.left >= outer.left && inner.top >= outer.top &&
           inner.right <= outer.right && inner.bottom <= outer.bottom;
  }

  [[nodiscard]] inline bool rect_contains_with_tolerance(
    const rect_t &outer,
    const rect_t &inner,
    long tolerance
  ) noexcept {
    if (!rect_valid(outer) || !rect_valid(inner) || tolerance < 0) {
      return false;
    }
    return static_cast<std::int64_t>(inner.left) >=
             static_cast<std::int64_t>(outer.left) - tolerance &&
           static_cast<std::int64_t>(inner.top) >=
             static_cast<std::int64_t>(outer.top) - tolerance &&
           static_cast<std::int64_t>(inner.right) <=
             static_cast<std::int64_t>(outer.right) + tolerance &&
           static_cast<std::int64_t>(inner.bottom) <=
             static_cast<std::int64_t>(outer.bottom) + tolerance;
  }

  [[nodiscard]] inline std::optional<rect_t> rect_intersection(
    const rect_t &left,
    const rect_t &right
  ) noexcept {
    rect_t intersection {
      std::max(left.left, right.left),
      std::max(left.top, right.top),
      std::min(left.right, right.right),
      std::min(left.bottom, right.bottom),
    };
    if (!rect_valid(intersection)) {
      return std::nullopt;
    }
    return intersection;
  }

  [[nodiscard]] inline std::optional<rect_t> windowed_video_viewport(
    const rect_t &client,
    const rect_t &document,
    const rect_t &video
  ) noexcept {
    if (!rect_valid(client) || !rect_valid(document) || !rect_valid(video)) {
      return std::nullopt;
    }
    const auto in_client = rect_intersection(client, video);
    return in_client ? rect_intersection(*in_client, document) : std::nullopt;
  }

  [[nodiscard]] inline bool credible_video_extent(const rect_t &video, const rect_t &client) noexcept {
    const auto client_area = rect_area(client);
    // Round the minimum up without overflowing on extreme desktop coordinates.
    const auto minimum_area = client_area / 20u + (client_area % 20u != 0u);
    return client_area > 0u && rect_area(video) >= minimum_area;
  }

  // Use the full element, never its clipped viewport. A small container
  // can have large children, and a cold document can initially have none.
  [[nodiscard]] inline bool skip_leaf_metadata(
    long children, bool confirmed_non_document, const std::optional<rect_t> &element,
    const rect_t &client, long tolerance
  ) noexcept {
    return children == 0 && confirmed_non_document && element && rect_valid(*element) &&
           rect_valid(client) && !credible_video_extent(*element, client) &&
           !rect_contains_with_tolerance(*element, client, tolerance);
  }

  // Shared by all busy documents in one census. A hung page cannot extend
  // the wait budget by exposing more children.
  inline constexpr unsigned document_retry_limit = 5;
  inline constexpr auto document_retry_delay = std::chrono::milliseconds(20);

  [[nodiscard]] constexpr bool retry_busy_document(
    bool busy, bool has_bounds, unsigned attempts
  ) noexcept {
    return busy && !has_bounds && attempts < document_retry_limit;
  }

  // A scrolled player can still cover 5% of a large browser while showing just
  // a strip of the source. Half of a 16:9 player is already 3.56:1, so a
  // 3:1 limit used to drop it as soon as it crossed the half-height line.
  // Keep through 4:1 while excluding the very wide, heavily padded remnants.
  // A native panorama, ordinary edge clipping and full-height portraits survive.
  [[nodiscard]] inline bool clipped_video_strip(const rect_t &element, const rect_t &visible) noexcept {
    const auto width = static_cast<std::int64_t>(visible.right) - visible.left;
    const auto height = static_cast<std::int64_t>(visible.bottom) - visible.top;
    return (width > 4 * height && 2 * height < static_cast<std::int64_t>(element.bottom) - element.top) ||
           (height > 4 * width && 2 * width < static_cast<std::int64_t>(element.right) - element.left);
  }

  [[nodiscard]] inline bool client_fills_monitor(const rect_t &client, const rect_t &monitor) noexcept {
    return rect_valid(client) && rect_valid(monitor) && client == monitor;
  }

  // Chromium occasionally reports a fullscreen IA2 rectangle one physical pixel
  // beyond the Win32 client rectangle. Accept only that bounded rounding error and
  // always return geometry clipped into the trusted outer coordinate space.
  [[nodiscard]] inline std::optional<rect_t> clip_if_within_tolerance(
    const rect_t &outer,
    const rect_t &inner,
    long tolerance = 1
  ) noexcept {
    if (!rect_contains_with_tolerance(outer, inner, tolerance)) {
      return std::nullopt;
    }
    return rect_intersection(outer, inner);
  }

  struct attribute_match_t {
    bool valid {};
    bool has_tag {};
    bool is_video {};
  };

  [[nodiscard]] inline attribute_match_t match_video_tag(std::wstring_view attributes) {
    constexpr std::size_t maximum_attributes_length = 64 * 1024;
    if (attributes.empty() || attributes.size() > maximum_attributes_length || attributes.find(L'\0') != std::wstring_view::npos) {
      return {};
    }

    auto valid_escape = [](wchar_t character) {
      return character == L'\\' || character == L':' || character == L',' ||
             character == L'=' || character == L';';
    };

    auto decode = [&](std::wstring_view encoded, std::wstring &decoded) {
      decoded.clear();
      decoded.reserve(encoded.size());
      bool escaped = false;
      for (const wchar_t character : encoded) {
        if (escaped) {
          if (!valid_escape(character)) {
            return false;
          }
          decoded.push_back(character);
          escaped = false;
        } else if (character == L'\\') {
          escaped = true;
        } else {
          decoded.push_back(character);
        }
      }
      return !escaped;
    };

    auto ascii_equal_folded = [](std::wstring_view left, std::wstring_view right) {
      if (left.size() != right.size()) {
        return false;
      }
      auto fold = [](wchar_t character) {
        if (character >= L'A' && character <= L'Z') {
          return static_cast<wchar_t>(character - L'A' + L'a');
        }
        return character;
      };
      for (std::size_t index = 0; index < left.size(); ++index) {
        if (fold(left[index]) != fold(right[index])) {
          return false;
        }
      }
      return true;
    };

    bool saw_video_tag = false;
    bool saw_any_tag = false;
    std::size_t token_start = 0;
    while (token_start < attributes.size()) {
      std::size_t token_end = token_start;
      bool escaped = false;
      for (; token_end < attributes.size(); ++token_end) {
        const wchar_t character = attributes[token_end];
        if (escaped) {
          escaped = false;
        } else if (character == L'\\') {
          if (token_end + 1 >= attributes.size() || !valid_escape(attributes[token_end + 1])) {
            return {};
          }
          escaped = true;
        } else if (character == L';') {
          break;
        }
      }
      if (escaped) {
        return {};
      }

      const auto token = attributes.substr(token_start, token_end - token_start);
      if (!token.empty()) {
        std::size_t separator = std::wstring_view::npos;
        escaped = false;
        for (std::size_t index = 0; index < token.size(); ++index) {
          const wchar_t character = token[index];
          if (escaped) {
            escaped = false;
          } else if (character == L'\\') {
            if (index + 1 >= token.size() || !valid_escape(token[index + 1])) {
              return {};
            }
            escaped = true;
          } else if (character == L':') {
            separator = index;
            break;
          }
        }
        if (escaped || separator == std::wstring_view::npos || separator == 0) {
          return {};
        }

        std::wstring key;
        std::wstring value;
        if (!decode(token.substr(0, separator), key) || !decode(token.substr(separator + 1), value)) {
          return {};
        }
        if (ascii_equal_folded(key, L"tag")) {
          if (saw_any_tag) {
            return {};
          }
          saw_any_tag = true;
          saw_video_tag = ascii_equal_folded(value, L"video");
        }
      }

      if (token_end == attributes.size()) {
        break;
      }
      token_start = token_end + 1;
    }

    return {.valid = true, .has_tag = saw_any_tag, .is_video = saw_video_tag};
  }

  struct video_candidate_t {
    long unique_id {};
    rect_t element_rect {};
    rect_t visible_rect {};
    // Windowed availability requires current video/document states and a visible
    // intersection. Containment remains diagnostic only. Fullscreen keeps its
    // separate availability/coverage policy, independent of document clipping.
    bool available {};
    bool fully_contained {};
    bool credible_size {};
    bool fullscreen_available {};
  };

  [[nodiscard]] inline bool needs_player_resample(
    const video_candidate_t &candidate, long document, long verified_document,
    long verified_video, rect_t verified_element, rect_t verified_viewport
  ) noexcept {
    return document == verified_document && candidate.unique_id == verified_video &&
           (!candidate.available || candidate.element_rect != verified_element ||
            candidate.visible_rect != verified_viewport);
  }

  [[nodiscard]] inline constexpr bool fullscreen_semantic_available(
    bool video_state_available,
    bool has_owning_document,
    bool document_state_available
  ) noexcept {
    return video_state_available && has_owning_document && document_state_available;
  }

  enum class selection_reason_e {
    none,
    single,
    largest,
    fullscreen,
    ambiguous,
    clipped_strip,
  };

  // Restaging reads one retained player. A subsequent whole-page audit can find
  // smaller videos as well. Both rankings grant the same windowed authority to
  // the winner, whose identity and exact bounds are checked separately.
  [[nodiscard]] inline constexpr selection_reason_e semantic_selection_reason(selection_reason_e reason) noexcept {
    return reason == selection_reason_e::largest ? selection_reason_e::single : reason;
  }

  struct selection_t {
    std::optional<std::size_t> index;
    selection_reason_e reason {selection_reason_e::none};
    // A tiny viewport grants no windowed authority. Only its own full-cover
    // element may still qualify via document clipping in an ordinary browser.
    std::optional<std::size_t> undersized_winner {};
    std::optional<std::size_t> clipped_winner {};
  };

  // Scrolling can take a verified player out of view during a long census.
  // Permit one prompt follow-up on activity in that document. The negative
  // result still clears the published document, so further empty scans back off.
  struct census_schedule_t {
    std::chrono::milliseconds on_activity {3000};

    [[nodiscard]] static census_schedule_t after_negative(
      selection_reason_e reason, long published_document, std::span<const long> inspected_documents
    ) noexcept {
      if ((reason == selection_reason_e::none || reason == selection_reason_e::clipped_strip) && published_document &&
          std::find(inspected_documents.begin(), inspected_documents.end(), published_document) != inspected_documents.end()) {
        return {std::chrono::milliseconds {200}};
      }
      return {};
    }

    [[nodiscard]] std::chrono::milliseconds delay(bool activity) const noexcept {
      return activity ? on_activity : std::chrono::seconds {15};
    }
  };

  [[nodiscard]] inline bool selection_can_stage_provisional(
    const selection_t &selection
  ) noexcept {
    return selection.index.has_value() &&
           (selection.reason == selection_reason_e::single ||
            selection.reason == selection_reason_e::largest ||
            selection.reason == selection_reason_e::fullscreen);
  }

  struct complete_census_policy_t {
    bool stage_selection {};
    bool revoke_cached_selection {};
    cached_selection_phase_e phase {cached_selection_phase_e::provisional};
    bool publish_ok {};
  };

  // A matching established cache was independently refreshed immediately before the census, so
  // replacing its retained handles does not reduce its authority. Every new unique selection is
  // provisional and must stay unpublished until cached_refresh_policy() runs on the next tick.
  [[nodiscard]] inline complete_census_policy_t complete_census_policy(
    const selection_t &selection,
    bool matches_established_selection
  ) noexcept {
    if (!selection_can_stage_provisional(selection)) {
      return {.revoke_cached_selection = true};
    }
    if (matches_established_selection) {
      return {
        .stage_selection = true,
        .phase = cached_selection_phase_e::established,
        .publish_ok = true,
      };
    }
    return {
      .stage_selection = true,
      .phase = cached_selection_phase_e::provisional,
      .publish_ok = false,
    };
  }

  [[nodiscard]] inline selection_t select_candidate(
    std::span<const video_candidate_t> candidates,
    const rect_t &client_rect
  ) {
    std::vector<std::size_t> eligible;
    eligible.reserve(candidates.size());
    for (std::size_t index = 0; index < candidates.size(); ++index) {
      const auto &candidate = candidates[index];
      if (!candidate.available || !candidate.credible_size || !rect_valid(candidate.element_rect) || !rect_valid(candidate.visible_rect)) {
        continue;
      }
      eligible.push_back(index);
    }

    if (eligible.empty()) {
      return {};
    }

    std::size_t largest_index = eligible.front();
    auto largest_area = rect_area(candidates[largest_index].element_rect);
    bool tied = false;
    for (const auto index : std::span(eligible).subspan(1)) {
      const auto area = rect_area(candidates[index].element_rect);
      if (area > largest_area) {
        largest_index = index;
        largest_area = area;
        tied = false;
      } else if (area == largest_area) {
        tied = true;
      }
    }
    if (tied) {
      return {.reason = selection_reason_e::ambiguous};
    }
    // Rank the complete semantic element before testing its visible viewport. Cropping the
    // main video must not promote a smaller advert, even when only a tiny sliver remains.
    const auto &largest = candidates[largest_index];
    if (!rect_contains(client_rect, largest.visible_rect) || !rect_contains(largest.element_rect, largest.visible_rect)) {
      return {};
    }
    if (!credible_video_extent(largest.visible_rect, client_rect)) {
      return {.undersized_winner = largest_index};
    }
    return {.index = largest_index, .reason = eligible.size() == 1u ? selection_reason_e::single : selection_reason_e::largest};
  }

  // Prefer the independently verified visible viewport for an ordinary browser client. Only a
  // currently verified full-monitor client preserves relaxed fullscreen priority, so harmless
  // element overscan/document clipping cannot tighten its established refresh requirements.
  // The relaxed fallback can still accept full-cover clones or clipped document geometry. Pick
  // a stable IA2 identity there so traversal-order churn does not change the retained object.
  [[nodiscard]] inline selection_t select_authority_candidate(
    std::span<const video_candidate_t> candidates,
    const rect_t &client_rect,
    long coordinate_tolerance = 1,
    bool verified_full_monitor_client = false
  ) {
    auto windowed = select_candidate(candidates, client_rect);
    if (windowed.index) {
      const auto &winner = candidates[*windowed.index];
      if (clipped_video_strip(winner.element_rect, winner.visible_rect)) {
        // Apply only after ranking. Never substitute a smaller video or a
        // full-client clone for a clipped winner in a non-fullscreen window.
        windowed = {.reason = selection_reason_e::clipped_strip, .clipped_winner = windowed.index};
        if (!verified_full_monitor_client) {
          return windowed;
        }
      }
    }
    if (windowed.index && !verified_full_monitor_client) {
      return windowed;
    }
    std::optional<std::size_t> fullscreen_index;
    if (rect_valid(client_rect) && coordinate_tolerance >= 0) {
      for (std::size_t index = 0; index < candidates.size(); ++index) {
        if (!verified_full_monitor_client && windowed.undersized_winner && index != *windowed.undersized_winner) {
          continue;
        }
        const auto &candidate = candidates[index];
        if (!candidate.fullscreen_available || !rect_contains_with_tolerance(candidate.element_rect, client_rect, coordinate_tolerance)) {
          continue;
        }
        if (!fullscreen_index || candidate.unique_id < candidates[*fullscreen_index].unique_id) {
          fullscreen_index = index;
        }
      }
    }
    if (fullscreen_index) {
      return {
        .index = *fullscreen_index,
        .reason = selection_reason_e::fullscreen,
      };
    }
    return windowed;
  }

  [[nodiscard]] inline std::optional<rect_t> selection_authority_rect(
    std::span<const video_candidate_t> candidates,
    const selection_t &selection,
    const rect_t &client_rect,
    long coordinate_tolerance = 1
  ) noexcept {
    if (!selection.index || *selection.index >= candidates.size()) {
      return std::nullopt;
    }
    const auto &candidate = candidates[*selection.index];
    if (selection.reason == selection_reason_e::fullscreen) {
      if (!candidate.fullscreen_available ||
          !rect_contains_with_tolerance(
            candidate.element_rect,
            client_rect,
            coordinate_tolerance
          )) {
        return std::nullopt;
      }
      return client_rect;
    }
    if (!candidate.available || !credible_video_extent(candidate.visible_rect, client_rect) ||
        !rect_contains(client_rect, candidate.visible_rect) || !rect_contains(candidate.element_rect, candidate.visible_rect) ||
        clipped_video_strip(candidate.element_rect, candidate.visible_rect)) {
      return std::nullopt;
    }
    return candidate.visible_rect;
  }

  // The retained document/video identities are authenticated by the caller. An unrelated
  // document layout change does not revoke a video whose exact geometry and visible authority
  // remain unchanged. Recompute the exact visible intersection of the CURRENT document/client.
  [[nodiscard]] inline bool windowed_cache_refresh_matches(
    const rect_t &cached_element_rect,
    const rect_t &cached_authority_rect,
    const rect_t &current_client_rect,
    const rect_t &current_document_rect,
    const rect_t &current_video_rect
  ) noexcept {
    if (current_video_rect != cached_element_rect) {
      return false;
    }
    const auto visible = windowed_video_viewport(
      current_client_rect,
      current_document_rect,
      current_video_rect
    );
    return visible && credible_video_extent(*visible, current_client_rect) &&
           !clipped_video_strip(current_video_rect, *visible) &&
           *visible == cached_authority_rect;
  }

  // Fullscreen cache refresh deliberately has no document-rectangle input. The authority is the
  // unchanged foreground client plus the retained semantic video identity; Chromium may clip or
  // relocate its document rectangle and may change harmless video overscan between full censuses.
  [[nodiscard]] inline bool fullscreen_cache_refresh_matches(
    long expected_video_unique_id,
    long observed_video_unique_id,
    const rect_t &cached_authority_rect,
    const rect_t &current_client_rect,
    const rect_t &current_video_rect,
    long coordinate_tolerance = 1
  ) noexcept {
    return expected_video_unique_id != 0 &&
           observed_video_unique_id == expected_video_unique_id &&
           cached_authority_rect == current_client_rect &&
           rect_contains_with_tolerance(
             current_video_rect,
             current_client_rect,
             coordinate_tolerance
           );
  }

  // What the exact refresh of a retained selection found.
  enum class cached_refresh_e {
    matches,  // The same objects with the same geometry: the selection stays.
    moved,  // The same available document and video; the video reports another element rectangle.
    lost,  // Anything else: an object that does not authenticate, another window, other geometry.
  };

  // The caller has authenticated the retained document and video and the unchanged foreground
  // client. Only a video that reports another element rectangle has moved: an unchanged
  // rectangle whose visible part differs is not taken as that.
  [[nodiscard]] inline cached_refresh_e authenticated_refresh_outcome(
    bool geometry_matches,
    const rect_t &cached_element_rect,
    const rect_t &current_video_rect
  ) noexcept {
    if (geometry_matches) {
      return cached_refresh_e::matches;
    }
    return current_video_rect == cached_element_rect ? cached_refresh_e::lost : cached_refresh_e::moved;
  }

  // A selection dropped only because its video moved is staged again in the tick that drops it,
  // from the same retained objects and with the geometry they have now. That tick still
  // publishes `changed`, and the next tick's exact refresh must read the same geometry again
  // before anything is published: one tick without authority instead of two. Every other
  // failure, a foreground change, and a selection that is not remembered wait for the next tick
  // or the census as before.
  [[nodiscard]] inline constexpr bool restage_in_failing_tick(
    cached_refresh_e refreshed,
    machine_event_policy_t events,
    bool established_once,
    unsigned restages_without_establishing
  ) noexcept {
    return refreshed == cached_refresh_e::moved &&
           !events.discard_completed_scan && !events.invalidate_semantic_state &&
           selection_worth_remembering(established_once, restages_without_establishing);
  }

  [[nodiscard]] inline const char *selection_reason_name(selection_reason_e reason) noexcept {
    switch (reason) {
      case selection_reason_e::none:
        return "none";
      case selection_reason_e::single:
        return "single";
      case selection_reason_e::largest:
        return "largest";
      case selection_reason_e::fullscreen:
        return "fullscreen";
      case selection_reason_e::ambiguous:
        return "ambiguous";
      case selection_reason_e::clipped_strip:
        return "clipped-strip";
    }
    return "unknown";
  }
}  // namespace video_dom_probe
