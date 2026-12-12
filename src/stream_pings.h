/**
 * @file src/stream_pings.h
 * @brief One initial UDP peer per media channel of an admitted session.
 */
#pragma once

#include "thread_safe.h"

#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace stream::detail {
  enum class media_lane_e : std::size_t { video, audio };

  // The receive thread can see a ping before its capture worker starts. Keep the
  // first matching endpoint until stop, so duplicates never redirect a stream.
  template<class Endpoint>
  class initial_pings_t {
  public:
    explicit initial_pings_t(std::string_view payload):
        payload_ {payload} {
    }

    bool accept(media_lane_e lane, std::string_view payload, const Endpoint &peer) {
      return !payload_.empty() && payload == payload_ && event(lane).try_raise(peer);
    }

    std::optional<Endpoint> wait(media_lane_e lane, std::chrono::milliseconds timeout) {
      return event(lane).view(timeout);
    }

    void stop() {
      for (auto &peer : peers_) {
        peer.stop();
      }
    }

  private:
    safe::event_t<Endpoint> &event(media_lane_e lane) {
      return peers_[static_cast<std::size_t>(lane)];
    }

    const std::string payload_;
    std::array<safe::event_t<Endpoint>, 2> peers_;
  };
}  // namespace stream::detail
