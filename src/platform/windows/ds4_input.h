/**
 * @file src/platform/windows/ds4_input.h
 * @brief Device-independent handling of the two DS4 contacts and sensor conversions.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace platf::detail {
  class ds4_contacts_t {
  public:
    std::optional<unsigned> find(std::uint32_t id) const {
      for (unsigned i = 0; i < slots.size(); ++i) {
        if (slots[i].pointer == id) {
          return i;
        }
      }
      return std::nullopt;
    }

    std::optional<unsigned> press(std::uint32_t id) {
      if (const auto existing = find(id)) {
        return existing;
      }
      for (unsigned i = 0; i < slots.size(); ++i) {
        if (!slots[i].pointer) {
          // Bit 7 means finger up. On wrap, skip a number still held by the other finger.
          do {
            next = (next + 1) & 0x7f;
          } while (next == slots[1 - i].tracking);
          slots[i] = {id, next};
          return i;
        }
      }
      return std::nullopt;
    }

    std::optional<unsigned> release(std::uint32_t id) {
      const auto i = find(id);
      if (i) {
        lift(slots[*i]);
      }
      return i;
    }

    void cancel_all() {
      for (auto &slot : slots) {
        lift(slot);
      }
    }

    std::uint8_t tracking(unsigned i) const {
      return slots[i].tracking;
    }

  private:
    struct slot_t {
      std::optional<std::uint32_t> pointer;
      std::uint8_t tracking = 0x80;
    };

    static void lift(slot_t &slot) {
      slot.pointer.reset();
      slot.tracking |= 0x80;
    }

    std::array<slot_t, 2> slots {};
    std::uint8_t next = 0;
  };

  /// The DS4 touchpad's reported resolution.
  inline constexpr int ds4_touchpad_width = 1920;
  inline constexpr int ds4_touchpad_height = 943;

  inline std::array<std::uint8_t, 3> ds4_touch_bytes(float x, float y) {
    const auto pixel = [](float value, int extent) {
      return std::isfinite(value) ? std::min(static_cast<int>(std::clamp(value, 0.0f, 1.0f) * extent), extent - 1) : 0;
    };
    const auto px = pixel(x, ds4_touchpad_width);
    const auto py = pixel(y, ds4_touchpad_height);
    return {
      static_cast<std::uint8_t>(px),
      static_cast<std::uint8_t>((px >> 8) | ((py & 0x0f) << 4)),
      static_cast<std::uint8_t>(py >> 4),
    };
  }

  inline std::int16_t ds4_calibrate(float raw, float bias, float scale) {
    // Keep the original truncation before calibration, then saturate before narrowing.
    if (std::isnan(raw)) {
      return 0;
    }
    const auto calibrated = (std::trunc(raw) + bias) / scale;
    return static_cast<std::int16_t>(std::clamp(calibrated, -32768.0f, 32767.0f));
  }
}  // namespace platf::detail
