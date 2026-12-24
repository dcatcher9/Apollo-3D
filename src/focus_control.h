#pragma once

#include <atomic>
#include <cstdint>

namespace config {
  // One instance per stream. Only the converter publishes observations and
  // only the control thread touches the subscription and last sent value.
  struct focus_control_t {
    enum status_e : std::uint8_t { unavailable, off, applied, pending };
    std::atomic_uint8_t requested {0};
    std::atomic_uint64_t observation {0};
    std::uint16_t subscription = 0;
    std::uint64_t last_sent = 0;

    void publish(std::uint32_t generation, std::uint8_t mode, status_e status) {
      observation.store((std::uint64_t(generation) << 32) | (std::uint64_t(mode) << 8) | status);
    }

    // Ignore observations from a superseded mode or pipeline. A sender can
    // request a new state while the previous picture is still being shown.
    status_e status(std::uint32_t generation, std::uint8_t mode) const {
      const auto value = observation.load();
      if ((value >> 32) != generation || std::uint8_t(value >> 8) != mode) return unavailable;
      const auto state = static_cast<status_e>(value & 255);
      if ((state == off && requested.load()) || (state == applied && !requested.load())) return pending;
      return state;
    }
  };
}
