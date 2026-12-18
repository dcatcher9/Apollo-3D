/**
 * @file src/platform/windows/host_sbs_telemetry_publisher.h
 * @brief What a Host 3D converter publishes to a subscribed client's Stats, and when.
 */
#pragma once
// The publisher owns the subscription, the event it raises, the sample sequence and every gate
// between a depth-health sample and its publication. It holds no reference into the converter:
// the converter tells it which input domain each submission belongs to, decides when an output
// is done, reads the estimator's cached health sample itself and hands the result in. Nothing
// here touches the GPU or waits; a sample that fails a gate is skipped, never queued.

// standard includes
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>

// local includes
#include "display.h"
#include "src/config.h"
#include "src/host_sbs/telemetry_perf.h"
#include "src/thread_safe.h"
#include "src/video.h"
#include "src/video_depth_estimator.h"

namespace platf::dxgi {
  class host_sbs_telemetry_publisher_t {
  public:
    using clock = std::chrono::steady_clock;
    using event_t = safe::mail_raw_t::event_t<::video::sbs_telemetry_snapshot_t>;
    using subscription_t = std::shared_ptr<::video::sbs_telemetry_subscription_t>;

    /// What every snapshot carries besides its sample; the converter's, read at publication.
    struct context_t {
      const config::video_t::sbs_t &settings;
      const std::shared_ptr<models::host_sbs_telemetry::collector> &performance;
    };

    /// A new output: takes the session's event and subscription and the renderer generation, and
    /// clears the sequence, every gate and the input domain.
    void reset(event_t event, subscription_t subscription, std::uint32_t generation) {
      event_ = std::move(event);
      subscription_ = std::move(subscription);
      generation_ = generation;
      sequence_ = 0;
      sample_gate_.reset();
      min_frame_id_ = 0;
      input_region_ = {};
      input_color_space_ = models::input_color_space::srgb;
      input_domain_valid_ = false;
      producer_failure_published_ = false;
      last_publish_attempt_ = {};
    }

    /// The domain of the picture about to be submitted as `frame_id`. A first or changed domain
    /// makes `frame_id` the oldest sample that may be published.
    void note_submission_domain(
      const models::depth_input_region_t &region,
      const models::input_color_space color_space,
      const std::uint64_t frame_id
    ) noexcept {
      if (
        !input_domain_valid_ ||
        // Telemetry admission is keyed before estimator submission, so both operands retain the
        // display-selected raster. Completed estimator/dump metadata carries est.input_region.
        !region.same_analysis_domain(input_region_) ||
        color_space != input_color_space_
      ) {
        // Stop an old-domain staging readback from publishing while the renderer is deliberately
        // flat and waiting for this newly observed ROI/full/transfer domain. The first completion
        // in the new domain establishes the new health-counter baseline.
        input_region_ = region;
        input_color_space_ = color_space;
        input_domain_valid_ = true;
        min_frame_id_ = frame_id;
      }
    }

    /// A completion reset the estimator's input domain: nothing sampled before it is published.
    void note_completed_domain_reset(const std::uint64_t completed_frame_id) noexcept {
      min_frame_id_ = std::max(min_frame_id_, completed_frame_id);
    }

    /// The oldest sampled frame that may be published.
    [[nodiscard]] std::uint64_t min_frame_id() const noexcept {
      return min_frame_id_;
    }

    /// A client asked for telemetry and there is an event to raise.
    [[nodiscard]] bool subscribed() const noexcept {
      return subscription_ && event_ && subscription_->enabled();
    }

    /// Call only while subscribed(). True, and `now` becomes the latest attempt, when the
    /// subscription's interval (at least 1 ms) has passed since the latest attempt.
    [[nodiscard]] bool attempt_due(const clock::time_point now) noexcept {
      const auto interval = std::chrono::milliseconds(std::max<std::uint16_t>(subscription_->interval_ms(), 1));
      if (last_publish_attempt_.time_since_epoch().count() != 0 && now - last_publish_attempt_ < interval) {
        return false;
      }
      last_publish_attempt_ = now;
      return true;
    }

    /// The renderer is not using the depth pipeline. A fail-flat producer's cached snapshot is
    /// historical, not live health data: one failure is published until a producer is back.
    void publish_inactive_producer(const context_t &context) {
      if (!producer_failure_published_) {
        publish_failure(context);
        producer_failure_published_ = true;
      }
    }

    /// The renderer uses the depth pipeline and this is its estimator's cached health sample.
    /// Only a new captured sample creates a health sequence; the control loop repeats the
    /// existing snapshot as a heartbeat and samples performance independently at send time.
    void publish_producer_result(const models::depth_telemetry_poll_result &result, const context_t &context) {
      producer_failure_published_ = false;
      if (result.failed) {
        publish_failure(context);
        return;
      }
      if (result.sample && result.sample->sampled_frame_id >= min_frame_id_) {
        publish_sample(*result.sample, context);
      }
    }

  private:
    std::uint32_t next_sequence() noexcept {
      if (++sequence_ == 0) {
        ++sequence_;
      }
      return sequence_;
    }

    ::video::sbs_telemetry_snapshot_t base_snapshot(
      const ::video::sbs_telemetry_sample_status_e status,
      const context_t &context
    ) {
      ::video::sbs_telemetry_snapshot_t snapshot;
      snapshot.status = status;
      snapshot.generation = generation_;
      snapshot.sequence = next_sequence();
      snapshot.performance = context.performance;
      ::video::apply_sbs_telemetry_config(snapshot, context.settings);
      return snapshot;
    }

    void publish_failure(const context_t &context) {
      if (event_) {
        // A recovery must supersede the failure even if its cached sample is unchanged.
        sample_gate_.reset();
        event_->raise(base_snapshot(::video::sbs_telemetry_sample_status_e::failed, context));
      }
    }

    void publish_sample(const models::depth_telemetry_sample &sample, const context_t &context) {
      if (!event_ || !sample_gate_.accept(sample.sampled_frame_id, sample.sampled_at)) {
        return;
      }

      auto snapshot = base_snapshot(::video::sbs_telemetry_sample_status_e::ready, context);
      snapshot.valid_fields =
        ::video::sbs_telemetry_valid_field::config |
        ::video::sbs_telemetry_valid_field::effective_pop |
        ::video::sbs_telemetry_valid_field::valid_fraction |
        ::video::sbs_telemetry_valid_field::faults;
      snapshot.depth_width = static_cast<std::uint16_t>(std::clamp(
        sample.depth_width,
        0,
        static_cast<int>(std::numeric_limits<std::uint16_t>::max())
      ));
      snapshot.depth_height = static_cast<std::uint16_t>(std::clamp(
        sample.depth_height,
        0,
        static_cast<int>(std::numeric_limits<std::uint16_t>::max())
      ));
      snapshot.pop_floor = snapshot.pop_ceiling = snapshot.effective_pop = sample.pop_strength;
      snapshot.edge_fraction = sample.edge_fraction;
      snapshot.zero_anchor_shift_px = sample.zero_anchor_shift_px;
      snapshot.subject_depth = sample.subject_depth;
      snapshot.valid_depth_fraction = sample.valid_depth_fraction;
      snapshot.effective_range_width = sample.effective_range_width;
      snapshot.empty_raw_count = sample.empty_raw_count;
      snapshot.collapsed_raw_count = sample.collapsed_raw_count;
      snapshot.sampled_frame_id = static_cast<std::uint32_t>(sample.sampled_frame_id);

      if (sample.profile_initialized) {
        snapshot.runtime_flags |= ::video::sbs_telemetry_runtime_flag::profile_initialized;
      }
      event_->raise(std::move(snapshot));
    }

    event_t event_;
    subscription_t subscription_;
    std::uint32_t generation_ = 0;
    std::uint32_t sequence_ = 0;
    detail::host_sbs_telemetry_sample_gate_t sample_gate_;
    std::uint64_t min_frame_id_ = 0;
    models::depth_input_region_t input_region_ {};
    models::input_color_space input_color_space_ = models::input_color_space::srgb;
    bool input_domain_valid_ = false;
    bool producer_failure_published_ = false;
    clock::time_point last_publish_attempt_ {};
  };
}  // namespace platf::dxgi
