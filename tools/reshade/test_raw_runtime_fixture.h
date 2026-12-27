// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Shared actual-runtime observations only. Calibration expectations and scenario
// entrypoints belong to each fixture.
#define SUNSHINE_RAW_SCENE_RUNTIME
#include "test_depth_selection_runtime.cpp"
#include <map>

namespace {
  struct raw_runtime_fixture : selection_fixture_t {
    bool normal = false;
    fs::path runtime_directory;
    // Once setup is done (the official runtime up, the boot FX removed and
    // native Game 3D rendering), the rest of the run plays game time on the
    // test add-on's clock (test_game3d_clock.h): it engages 120 s ahead of
    // the real tick and each Present is one 16 ms frame. --wall-clock keeps
    // the real clock.
    void engage_game_clock() {
      require(clock.bind(GetModuleHandleW(L"SunshineSBSTest.addon64")), "The test add-on lacks its game clock exports");
      clock.engage();
    }
    float scalar(const char *name) {
      float value = 0;
      observed.runtime->get_uniform_value_float(uniform(name), &value, 1);
      return value;
    }
    bool ready() {
      if (!observed.runtime || !observed.renders) return false;
      const auto handle = uniform("Sunshine_CameraDepthReady", false);
      bool value = false;
      if (handle.handle) observed.runtime->get_uniform_value_bool(handle, &value, 1);
      return value;
    }
    std::array<float, 2> zero() {
      std::array<float, 2> value {};
      observed.runtime->get_uniform_value_float(uniform("Sunshine_CameraConvergence"), value.data(), 2);
      return value;
    }
    std::vector<std::uint8_t> check_current_mono() {
      return check_current_mono(read(exported.p));
    }
    // Packed SBS from an FX export or a native render capture share one layout.
    std::vector<std::uint8_t> check_current_mono(std::vector<std::uint8_t> pixels) {
      std::map<std::uint32_t, sunshine_depth3d_color::rgb> pq_cache;
      double maximum = 0;
      for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) {
        const size_t i = size_t(y) * width + x;
        sunshine_depth3d_color::rgb expected {};
        if (color == 2) {
          for (unsigned c = 0; c < 3; ++c) {
            std::uint16_t half = 0;
            std::memcpy(&half, source_bytes.data() + i * 8 + c * 2, 2);
            expected[c] = half_float(half);
          }
        } else {
          std::uint32_t packed = 0;
          std::memcpy(&packed, source_bytes.data() + i * 4, 4);
          auto found = pq_cache.find(packed);
          if (found == pq_cache.end()) {
            const sunshine_depth3d_color::rgb code {double(packed & 1023) / 1023., double((packed >> 10) & 1023) / 1023., double((packed >> 20) & 1023) / 1023.};
            // A PQ export repeats the game's own codes.
            found = pq_cache.emplace(packed, color == 3 && packed_export(pixels) ? code : sunshine_depth3d_color::decoded(code, color)).first;
          }
          expected = found->second;
        }
        for (unsigned c = 0; c < 3; ++c) {
          const float left = channel(pixels, x, y, c), right = channel(pixels, width + x, y, c);
          require(std::isfinite(left) && std::isfinite(right), "Automatic mono fallback contains non-finite color");
          const double scale = std::max(1., std::abs(expected[c]));
          maximum = std::max({maximum, std::abs(left - expected[c]) / scale, std::abs(right - expected[c]) / scale});
          require(std::abs(left - right) <= .002 * scale, "Automatic fallback does not repeat the same source image in both eyes");
        }
      }
      std::printf("MEASURE current-source mono fallback relative color error=%.9g\n", maximum);
      require(maximum < .003, "Automatic fallback differs from actual current source color beyond HDR export precision");
      return pixels;
    }
  };
}
