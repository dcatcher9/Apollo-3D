// SPDX-License-Identifier: GPL-3.0-only
#include "src/reshade_bridge_protocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
  ::reshade_bridge::metadata_t valid_bridge_metadata() {
    ::reshade_bridge::metadata_t metadata;
    metadata.producer_pid = 42;
    metadata.producer_creation_time = 123;
    metadata.window = 456;
    metadata.adapter_luid = 789;
    metadata.generation = 1;
    metadata.accepted_consumer_nonce = 1;
    metadata.source_width = 1920;
    metadata.source_height = 1080;
    metadata.packed_width = 3840;
    metadata.packed_height = 1080;
    metadata.dxgi_format = 28;
    for (std::uint32_t i = 0; i < ::reshade_bridge::slot_count; ++i) {
      metadata.texture_handles[i] = i + 1;
    }
    metadata.ready_fence_handle = ::reshade_bridge::slot_count + 1;
    return metadata;
  }
}  // namespace

TEST(ReShadeBridgeProtocol, RequiresVersionedIdentityAndCompleteSynchronizationHandles) {
  using namespace ::reshade_bridge;
  const auto valid = valid_bridge_metadata();
  ASSERT_TRUE(valid_metadata(valid));
  for (const auto mutate : std::array<void (*)(metadata_t &), 14> {
         [](metadata_t &m) {
           m.signature ^= 1;
         },
         [](metadata_t &m) {
           m.protocol_version = version + 1;
         },
         [](metadata_t &m) {
           m.protocol_version = version - 1;  // Protocol 4: the same bytes, another strength.
         },
         [](metadata_t &m) {
           --m.metadata_bytes;
         },
         [](metadata_t &m) {
           m.producer_pid = 0;
         },
         [](metadata_t &m) {
           m.producer_creation_time = 0;
         },
         [](metadata_t &m) {
           m.window = 0;
         },
         [](metadata_t &m) {
           m.generation = 0;
         },
         [](metadata_t &m) {
           m.generation = max_generation + 1;
         },
         [](metadata_t &m) {
           m.accepted_consumer_nonce = 0;
         },
         [](metadata_t &m) {
           m.ready_fence_handle = 0;
         },
         [](metadata_t &m) {
           m.texture_handles[1] = 0;
         },
         [](metadata_t &m) {
           m.texture_handles[slot_count - 1] = 0;  // The fourth slot is as required as the others.
         },
         [](metadata_t &m) {
           m.image_layout = static_cast<layout>(2);
         },
       }) {
    auto candidate = valid;
    mutate(candidate);
    EXPECT_FALSE(valid_metadata(candidate));
  }
}

TEST(ReShadeBridgeProtocol, SourceDescriptionNeedsNoConsumerRingButTheSameSourceRules) {
  using namespace ::reshade_bridge;
  // What a producer publishes while no consumer is attached: its source, without a ring.
  auto source = valid_bridge_metadata();
  source.generation = 0;
  source.accepted_consumer_nonce = 0;
  source.ready_fence_handle = 0;
  for (auto &handle : source.texture_handles) {
    handle = 0;
  }
  EXPECT_TRUE(valid_source_metadata(source));
  EXPECT_FALSE(valid_metadata(source));
  EXPECT_TRUE(valid_source_metadata(valid_bridge_metadata()));

  // The bare identity published after the producer stops is no source.
  auto identity = source;
  identity.source_width = identity.source_height = identity.packed_width = identity.packed_height = 0;
  identity.dxgi_format = 0;
  EXPECT_FALSE(valid_source_metadata(identity));
  for (const auto mutate : std::array<void (*)(metadata_t &), 6> {
         [](metadata_t &m) {
           m.window = 0;
         },
         [](metadata_t &m) {
           m.packed_width = m.source_width;
         },
         [](metadata_t &m) {
           m.generation = max_generation + 1;
         },
         [](metadata_t &m) {
           m.color_transfer = transfer::scrgb;
         },
         [](metadata_t &m) {
           m.dxgi_format = 10;  // PQ is 10-bit only.
           m.color_transfer = transfer::pq;
         },
         [](metadata_t &m) {
           m.protocol_version = version - 1;
         },
       }) {
    auto candidate = source;
    mutate(candidate);
    EXPECT_FALSE(valid_source_metadata(candidate));
  }
}

TEST(ReShadeBridgeProtocol, RejectsHalfSbsOversizedAndColorIncoherentMetadata) {
  using namespace ::reshade_bridge;
  auto metadata = valid_bridge_metadata();
  EXPECT_TRUE(valid_metadata(metadata));
  metadata.packed_width = metadata.source_width;
  EXPECT_FALSE(valid_metadata(metadata));
  metadata = valid_bridge_metadata();
  metadata.source_width = std::numeric_limits<std::uint32_t>::max();
  EXPECT_FALSE(valid_metadata(metadata));
  metadata = valid_bridge_metadata();
  --metadata.source_height;
  --metadata.packed_height;
  EXPECT_FALSE(valid_metadata(metadata));
  metadata = valid_bridge_metadata();
  metadata.color_transfer = transfer::scrgb;
  EXPECT_FALSE(valid_metadata(metadata));
  metadata.dxgi_format = 10;
  EXPECT_TRUE(valid_metadata(metadata));
  metadata.color_transfer = static_cast<transfer>(3);
  EXPECT_FALSE(valid_metadata(metadata));
  metadata.color_transfer = static_cast<transfer>(4);
  metadata.dxgi_format = 24;
  EXPECT_FALSE(valid_metadata(metadata));
}

TEST(ReShadeBridgeProtocol, PqTransferRequiresTenBitStorageAtThisProtocol) {
  using namespace ::reshade_bridge;
  auto metadata = valid_bridge_metadata();
  metadata.color_transfer = transfer::pq;
  metadata.dxgi_format = 24;  // R10G10B10A2_UNORM
  EXPECT_TRUE(valid_metadata(metadata));
  // No transfer of another protocol is read, of protocol 4 with its equal layout neither.
  for (const auto protocol : {1u, 2u, 3u, 4u, version + 1}) {
    metadata.protocol_version = protocol;
    EXPECT_FALSE(valid_metadata(metadata)) << protocol;
  }
  metadata.protocol_version = version;
  for (const auto format : {10u, 28u, 87u, 0u}) {
    metadata.dxgi_format = format;
    EXPECT_FALSE(valid_metadata(metadata)) << format;
  }
  // The same protocol carries the other transfers.
  metadata = valid_bridge_metadata();
  EXPECT_TRUE(valid_metadata(metadata));
  metadata.color_transfer = transfer::scrgb;
  metadata.dxgi_format = 10;
  EXPECT_TRUE(valid_metadata(metadata));
  metadata.dxgi_format = 24;
  EXPECT_FALSE(valid_metadata(metadata));
}

TEST(ReShadeBridgeProtocol, CapabilitiesBindToTheNonceTheyWereWrittenWith) {
  using namespace ::reshade_bridge;
  EXPECT_EQ(offsetof(shared_state_t, capability_nonce), 144u);
  EXPECT_EQ(offsetof(shared_state_t, consumer_capabilities), 152u);
  EXPECT_EQ(offsetof(shared_state_t, consumer_protocol), 156u);
  EXPECT_EQ(offsetof(shared_state_t, slots), 192u);
  EXPECT_EQ(sizeof(shared_state_t), 448u);
  // A consumer's strength binds to its own nonce the same way.
  EXPECT_EQ(offsetof(shared_state_t, strength_nonce), 160u);
  EXPECT_EQ(offsetof(shared_state_t, consumer_strength_milli), 168u);
  EXPECT_EQ(answered_strength_scale(7, 7, 1750), 1.f);
  EXPECT_EQ(answered_strength_scale(7, 7, 3500), 2.f);
  EXPECT_EQ(answered_strength_scale(7, 7, 2000), 2000.f / 1750.f);
  EXPECT_EQ(answered_strength_scale(7, 7, 1), 0.f);  // The smallest is exactly flat.
  EXPECT_EQ(answered_strength_scale(7, 7, 2), 2.f / 1750.f);
  EXPECT_EQ(answered_strength_scale(7, 7, 4800), 4800.f / 1750.f);
  for (const std::uint32_t outside : {0u, 4801u}) {
    EXPECT_EQ(answered_strength_scale(7, 7, outside), 1.f) << outside;
  }
  EXPECT_EQ(answered_strength_scale(7, 6, 2500), 1.f);
  EXPECT_EQ(answered_strength_scale(0, 0, 2500), 1.f);
  EXPECT_EQ(strength_as_milli(1.75f), 1750u);
  EXPECT_EQ(strength_as_milli(0.001f), 1u);
  EXPECT_EQ(strength_as_milli(4.8f), 4800u);
  EXPECT_EQ(strength_as_milli(0.f), 0u);
  EXPECT_EQ(strength_as_milli(4.81f), 0u);
  EXPECT_EQ(strength_as_milli(std::numeric_limits<float>::quiet_NaN()), 0u);
  EXPECT_EQ(answered_capabilities(7, 7, consumer_accepts_pq), consumer_accepts_pq);
  // The declared protocol binds to its nonce the same way: a producer answers only a consumer that
  // declared its own version for the request it answers.
  EXPECT_EQ(answered_protocol(7, 7, version), version);
  EXPECT_EQ(answered_protocol(7, 7, version - 1), version - 1);
  EXPECT_EQ(answered_protocol(8, 7, version), 0u);
  EXPECT_EQ(answered_protocol(0, 0, version), 0u);
  // The HDR10-stream bit is its own wire bit, bound to the nonce like PQ acceptance.
  EXPECT_EQ(consumer_stream_pq, 2u);
  EXPECT_EQ(answered_capabilities(7, 7, consumer_accepts_pq | consumer_stream_pq), 3u);
  EXPECT_EQ(answered_capabilities(8, 7, consumer_stream_pq), 0u);
  // A replaced consumer's (stale) capabilities never apply to the nonce being answered, and
  // an old consumer that never writes them reads as zero.
  EXPECT_EQ(answered_capabilities(8, 7, consumer_accepts_pq), 0u);
  EXPECT_EQ(answered_capabilities(8, 0, 0), 0u);
  EXPECT_EQ(answered_capabilities(0, 0, consumer_accepts_pq), 0u);
}

TEST(ReShadeBridgeProtocol, ScalesSameAspectEyesAndFitsOtherAspectsWithoutDistortion) {
  using namespace ::reshade_bridge;
  const auto metadata = valid_bridge_metadata(); // 1920x1080 eyes.
  EXPECT_EQ(fit_output(metadata, 3840, 1080), output_fit::exact);
  EXPECT_EQ(fit_output(metadata, 7680, 2160), output_fit::scaled);
  EXPECT_EQ(fit_output(metadata, 5120, 1440), output_fit::scaled);
  EXPECT_EQ(fit_output(metadata, 3838, 1080), output_fit::scaled); // Rounding-sized differences.
  // Another aspect is fitted into each eye; exactly half of an eye still fits.
  EXPECT_EQ(fit_output(metadata, 6880, 1440), output_fit::fitted); // 21:9 eyes: pillarboxed.
  EXPECT_EQ(fit_output(metadata, 1920, 1080), output_fit::fitted); // Half-width SBS: 960x540.
  // Under half of an eye on either axis, or an odd raster, is refused.
  EXPECT_EQ(fit_output(metadata, 1920, 1084), output_fit::refused);
  EXPECT_EQ(fit_output(metadata, 3840 * 3, 1080), output_fit::refused);
  EXPECT_EQ(fit_output(metadata, 3841, 1080), output_fit::refused); // Odd packed width.
  EXPECT_EQ(fit_output(metadata, 3840, 1201), output_fit::refused); // Odd fitted height.
  EXPECT_EQ(fit_output(metadata, 3844, 1081), output_fit::scaled); // Within 0.5%: no even rule.
  EXPECT_EQ(fit_output(metadata, 3846, 1200), output_fit::refused); // Odd fitted eye width.
  EXPECT_EQ(fit_output(metadata, 3840, 0), output_fit::refused);
  // Even rounding never changes the eye's aspect by more than 0.5%: 4x2 eyes in 2x2 output eyes
  // would be 2x1 rows, rounded to 2x2.
  EXPECT_EQ(place_output(8, 2, 4, 2).fit, output_fit::refused);
  EXPECT_EQ(place_output(8, 2, 8, 4).fit, output_fit::fitted);
  // 800x403 eyes in 400x400 eyes: 201.5 rows rounded to 202 (0.25%) is fitted. 800x199 eyes in
  // 400x198 eyes: 99.5 rows rounded to 100 (0.5%) covers half of the eye but is refused.
  EXPECT_EQ(place_output(2 * 800, 403, 2 * 400, 400).fit, output_fit::fitted);
  EXPECT_EQ(place_output(2 * 800, 199, 2 * 400, 198).fit, output_fit::refused);
  EXPECT_EQ(place_output(0, 0, 0, 0).fit, output_fit::refused);
  EXPECT_EQ(place_output(0, 1080, 3840, 1080).fit, output_fit::refused);
}

TEST(ReShadeBridgeProtocol, FittedEyesAreCentredOnEvenRectangles) {
  using namespace ::reshade_bridge;
  const auto expect_rect = [](const output_placement_t &placement, output_fit fit, eye_rect_t eye) {
    EXPECT_EQ(placement.fit, fit);
    EXPECT_EQ(placement.eye.x, eye.x);
    EXPECT_EQ(placement.eye.y, eye.y);
    EXPECT_EQ(placement.eye.width, eye.width);
    EXPECT_EQ(placement.eye.height, eye.height);
  };
  // 16:10 eyes into 16:9 stream eyes: s = 0.9, pillarboxed by 96 pixels on each side.
  expect_rect(place_output(3840, 1200, 3840, 1080), output_fit::fitted, {96, 0, 1728, 1080});
  // 64:27 eyes into 43:18 eyes: s = 4/3; 3413.3 rounds to 3414, centred on an even x (12 + 14).
  expect_rect(place_output(5120, 1080, 6880, 1440), output_fit::fitted, {12, 0, 3414, 1440});
  // 16:9 eyes into 16:10 eyes: letterboxed, 1080 * 1920 / 1920 = 1080 rows, 60 above and below.
  expect_rect(place_output(3840, 1080, 3840, 1200), output_fit::fitted, {0, 60, 1920, 1080});
  // 4:3 eyes into 16:9 eyes: 1440x1080, 240 each side.
  expect_rect(place_output(2048, 768, 3840, 1080), output_fit::fitted, {240, 0, 1440, 1080});
  // 21:9 eyes into 16:9 eyes: 2560x1080 into 1920x1080 is 1920x810 at y = 135, snapped to 134.
  expect_rect(place_output(5120, 1080, 3840, 1080), output_fit::fitted, {0, 134, 1920, 810});
  // Exact and scaled fill the whole eye.
  expect_rect(place_output(3840, 1080, 3840, 1080), output_fit::exact, {0, 0, 1920, 1080});
  expect_rect(place_output(3840, 1080, 7680, 2160), output_fit::scaled, {0, 0, 3840, 2160});
  // Every fitted rectangle is even, inside its half, at least half of it, and uniformly scaled
  // (each fitted side within one pixel of the exact scale applied to the source side).
  for (const auto &[sw, sh] : std::array<std::pair<std::uint32_t, std::uint32_t>, 6> {{{1920, 1200}, {2560, 1080}, {1280, 1024}, {3840, 1600}, {1366, 768}, {800, 600}}}) {
    for (const auto &[ow, oh] : std::array<std::pair<std::uint32_t, std::uint32_t>, 5> {{{1920, 1080}, {3440, 1440}, {2560, 1600}, {1280, 720}, {1600, 1200}}}) {
      const auto placement = place_output(2 * sw, sh, 2 * ow, oh);
      if (placement.fit != output_fit::fitted) {
        continue;
      }
      SCOPED_TRACE(std::to_string(sw) + "x" + std::to_string(sh) + " into " + std::to_string(ow) + "x" + std::to_string(oh));
      const auto &eye = placement.eye;
      EXPECT_EQ(eye.x % 2, 0u);
      EXPECT_EQ(eye.y % 2, 0u);
      EXPECT_EQ(eye.width % 2, 0u);
      EXPECT_EQ(eye.height % 2, 0u);
      EXPECT_LE(eye.x + eye.width, ow);
      EXPECT_LE(eye.y + eye.height, oh);
      EXPECT_GE(2 * eye.width, ow);
      EXPECT_GE(2 * eye.height, oh);
      EXPECT_TRUE(eye.width == ow || eye.height == oh);
      const double scale = std::min(double(ow) / sw, double(oh) / sh);
      EXPECT_LE(std::abs(eye.width - scale * sw), 1.0);
      EXPECT_LE(std::abs(eye.height - scale * sh), 1.0);
      // Centred: the two bars differ by at most two pixels (one even snap).
      EXPECT_LE(int(ow - eye.width - eye.x) - int(eye.x), 2);
      EXPECT_GE(int(ow - eye.width - eye.x) - int(eye.x), 0);
      EXPECT_LE(int(oh - eye.height - eye.y) - int(eye.y), 2);
      EXPECT_GE(int(oh - eye.height - eye.y) - int(eye.y), 0);
    }
  }
}

TEST(ReShadeBridgeProtocol, FourSlotLayoutKeepsTheSharedHeaderAndRefusesEveryOtherProtocol) {
  using namespace ::reshade_bridge;
  EXPECT_EQ(version, 5u);
  EXPECT_EQ(slot_count, 4u);
  EXPECT_EQ(sizeof(metadata_t), 128u);
  EXPECT_EQ(sizeof(slot_t), 64u);
  EXPECT_EQ(sizeof(shared_state_t), 448u);
  EXPECT_EQ(offsetof(shared_state_t, slots), 192u);
  // Every protocol's header sits where protocols 1-3 had it, so either side reads another
  // release's version before anything else.
  EXPECT_EQ(offsetof(shared_state_t, shared_bytes), 4u);
  EXPECT_EQ(offsetof(shared_state_t, metadata) + offsetof(metadata_t, signature), 16u);
  EXPECT_EQ(offsetof(shared_state_t, metadata) + offsetof(metadata_t, protocol_version), 24u);
  EXPECT_EQ(offsetof(shared_state_t, metadata) + offsetof(metadata_t, metadata_bytes), 28u);
  EXPECT_TRUE(same_protocol(448, magic, version, 128));
  EXPECT_FALSE(same_protocol(384, magic, 2, 120));  // A protocol 2 add-on.
  EXPECT_FALSE(same_protocol(384, magic, 3, 120));  // A protocol 3 (PQ) add-on.
  EXPECT_FALSE(same_protocol(448, magic, 4, 128));  // A protocol 4 add-on: the same bytes, another strength.
  EXPECT_FALSE(same_protocol(448, magic, version + 1, 128));  // A later protocol of this size.
  EXPECT_FALSE(same_protocol(448, magic, version, 120));
  EXPECT_FALSE(same_protocol(448, 0, version, 128));
  EXPECT_FALSE(same_protocol(0, 0, 0, 0));  // A mapping still being initialised.

  // A word this reader does not know says nothing, like zero.
  EXPECT_EQ(own_stereo_from(5), own_stereo_e::off);
  EXPECT_EQ(own_stereo_from(6), own_stereo_e::unsaid);

  auto metadata = valid_bridge_metadata();
  slot_t slot;
  slot.cursor_plane_flags = cursor_plane_present;
  slot.ui_parallax_uv = 0.005f;
  for (const auto earlier : {1u, 2u, 3u, 4u}) {
    metadata.protocol_version = earlier;
    EXPECT_FALSE(valid_metadata(metadata)) << earlier;
    float value = 1.0f;
    EXPECT_FALSE(read_ui_parallax(earlier, slot, value)) << earlier;
    EXPECT_EQ(value, 0.0f);
  }
}

TEST(ReShadeBridgeProtocol, CarriesResolvedSignedEyeUvWithoutRescalingOrClamping) {
  using namespace ::reshade_bridge;
  slot_t slot;
  float value = 1.0f;
  ASSERT_TRUE(read_ui_parallax(version, slot, value));
  EXPECT_EQ(value, 0.0f);

  slot.cursor_plane_flags = cursor_plane_present;
  for (const auto expected : {-maximum_ui_parallax_uv, -0.00375f, 0.0f, 0.00375f, maximum_ui_parallax_uv}) {
    slot.ui_parallax_uv = expected;
    ASSERT_TRUE(read_ui_parallax(version, slot, value));
    EXPECT_EQ(value, expected);
  }
}

TEST(ReShadeBridgeProtocol, RejectsMalformedPlaneExtensionsAndUnknownVersions) {
  using namespace ::reshade_bridge;
  slot_t slot;
  slot.cursor_plane_flags = cursor_plane_present;
  for (const auto invalid : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), 0.040001f, -0.040001f}) {
    slot.ui_parallax_uv = invalid;
    float value = 1.0f;
    EXPECT_FALSE(read_ui_parallax(version, slot, value));
    EXPECT_EQ(value, 0.0f);
  }
  slot.ui_parallax_uv = 0.005f;
  for (const auto flags : {0u, 2u, cursor_plane_present | 2u, UINT32_MAX}) {
    slot.cursor_plane_flags = flags;
    float value = 1.0f;
    EXPECT_FALSE(read_ui_parallax(version, slot, value));
    EXPECT_EQ(value, 0.0f);
  }
  slot.cursor_plane_flags = cursor_plane_present;
  slot.ui_parallax_uv = 0.005f;
  float current = 0.0f;
  EXPECT_TRUE(read_ui_parallax(version, slot, current));
  EXPECT_EQ(current, 0.005f);
  for (const auto invalid_version : {0u, version - 1u, version + 1u, UINT32_MAX}) {
    float value = 1.0f;
    EXPECT_FALSE(read_ui_parallax(invalid_version, slot, value));
    EXPECT_EQ(value, 0.0f);
  }
}

#include "src/platform/windows/game3d_text_hook.h"
#include "src/platform/windows/reshade_bridge.h"
#include "src/reshade_bridge_strength.h"
#include "tests/tests_log_checker.h"

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

TEST(ReShadeBridgeProtocol, VolumeAloneUpdatesOnlyTheCurrentConsumer) {
  using namespace ::reshade_bridge;
  shared_state_t state {};
  declare_strength(state, {41, 1750});
  for (int i : {0, 100, 200, 300, 350, 5, 0, 351, -1}) {
    update_strength(state, {41, 1750, encode_volume(i)});
    EXPECT_EQ(answered_volume(41, read_strength(state)), i > 0 && i <= 350 ? i : 0);
    EXPECT_EQ(answered_volume(42, read_strength(state)), 0u);
  }
  declare_strength(state, {42, 1750, encode_volume(50)});
  update_strength(state, {41, 1750, encode_volume(150)});
  EXPECT_EQ(answered_volume(42, read_strength(state)), 50u);
}

TEST(ReShadeBridgeProtocol, ReplacementBetweenStrengthReadAndWriteWins) {
  using namespace ::reshade_bridge;
  shared_state_t state {};
  declare_strength(state, {41, 1750});
  const auto prior = read_strength(state);
  declare_strength(state, {42, 1500});
  const strength_request_t replacement {42, 1500};
  EXPECT_EQ(compare_exchange_strength(state, prior, {41, 2500}), replacement);
  EXPECT_EQ(read_strength(state), replacement);
  update_strength(state, {42, 2000});
  EXPECT_EQ(read_strength(state).milli, 2000u);
}

namespace {
  using Microsoft::WRL::ComPtr;
  namespace protocol = ::reshade_bridge;
  namespace receiver = platf::reshade_bridge;
  using bridge_clock_t = std::chrono::steady_clock;

  struct shared_ring_t {
    std::array<ComPtr<ID3D11Texture2D>, protocol::slot_count> textures;
    std::array<HANDLE, protocol::slot_count> handles {};
    ComPtr<ID3D11Fence> ready_fence;
    HANDLE fence_handle = nullptr;

    ~shared_ring_t() {
      for (auto handle : handles) {
        if (handle) {
          CloseHandle(handle);
        }
      }
      if (fence_handle) {
        CloseHandle(fence_handle);
      }
    }
  };

  class ReShadeBridgeGpu: public testing::Test {
  protected:
    static constexpr int source_width = 4;
    static constexpr int packed_width = source_width * 2;
    static constexpr int height = 2;
    const RECT source_rect {100, 200, 100 + source_width, 200 + height};

    void SetUp() override {
      constexpr D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0;
      D3D_FEATURE_LEVEL actual {};
      const auto created = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &requested, 1, D3D11_SDK_VERSION, &producer, &actual, &producer_context);
      if (FAILED(created)) {
        GTEST_SKIP() << "Hardware D3D11 is unavailable: " << std::hex << created;
      }
      if (FAILED(producer.As(&producer5)) || FAILED(producer_context.As(&producer_context4))) {
        GTEST_SKIP() << "D3D11 shared-fence interfaces are unavailable";
      }
      ComPtr<IDXGIDevice> dxgi_device;
      ASSERT_EQ(producer.As(&dxgi_device), S_OK);
      ComPtr<IDXGIAdapter> adapter;
      ASSERT_EQ(dxgi_device->GetAdapter(&adapter), S_OK);
      DXGI_ADAPTER_DESC adapter_desc {};
      ASSERT_EQ(adapter->GetDesc(&adapter_desc), S_OK);
      std::memcpy(&adapter_luid, &adapter_desc.AdapterLuid, sizeof(adapter_luid));
      ASSERT_EQ(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &requested, 1, D3D11_SDK_VERSION, &consumer, &actual, &consumer_context), S_OK);

      const auto name = std::wstring(protocol::mapping_prefix) + std::to_wstring(GetCurrentProcessId());
      mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(protocol::shared_state_t), name.c_str());
      ASSERT_NE(mapping, nullptr);
      ASSERT_NE(GetLastError(), ERROR_ALREADY_EXISTS);
      state = static_cast<protocol::shared_state_t *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(protocol::shared_state_t)));
      ASSERT_NE(state, nullptr);
      *state = protocol::shared_state_t {};
      FILETIME creation {}, exit {}, kernel {}, user {};
      ASSERT_TRUE(GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user));
      std::memcpy(&creation_time, &creation, sizeof(creation_time));
      observed.status = platf::foreground_window::status_e::ok;
      observed.process_id = GetCurrentProcessId();
      observed.window = 0x12345;
      observed.client_screen_rect = {source_rect.left, source_rect.top, source_rect.right, source_rect.bottom};
      protocol::metadata_t identity;
      identity.producer_pid = GetCurrentProcessId();
      identity.producer_creation_time = creation_time;
      identity.window = observed.window;
      write_metadata(identity);
      bridge = make_receiver();
      EXPECT_FALSE(poll());
      ASSERT_NE(state->consumer_nonce, 0u);
      ASSERT_TRUE(new_generation());
    }

    void TearDown() override {
      if (copy_gate_active) {
        signal_ready(copy_gate_value);
      }
      bridge.reset();
      rings.clear();
      if (state) {
        UnmapViewOfFile(state);
      }
      if (mapping) {
        CloseHandle(mapping);
      }
    }

    std::unique_ptr<receiver::receiver_t> make_receiver() {
      return std::make_unique<receiver::receiver_t>(consumer.Get(), consumer_context.Get(), [this]() {
        return observed;
      });
    }

    std::optional<receiver::frame_t> poll() {
      return bridge->poll(source_rect, packed_width, height);
    }

    void write_metadata(const protocol::metadata_t &metadata) {
      InterlockedIncrement(reinterpret_cast<volatile LONG *>(&state->metadata_sequence));
      MemoryBarrier();
      state->metadata = metadata;
      MemoryBarrier();
      InterlockedIncrement(reinterpret_cast<volatile LONG *>(&state->metadata_sequence));
    }

    bool new_generation(
      DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM,
      protocol::transfer transfer = protocol::transfer::srgb,
      int render_width = source_width,
      int render_height = height,
      std::uint32_t protocol_version = protocol::version
    ) {
      auto ring = std::make_unique<shared_ring_t>();
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = render_width * 2;
      desc.Height = render_height;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
      desc.Format = format;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
      desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
      for (std::size_t i = 0; i < protocol::slot_count; ++i) {
        if (FAILED(producer->CreateTexture2D(&desc, nullptr, &ring->textures[i]))) {
          return false;
        }
        ComPtr<IDXGIResource1> resource;
        if (FAILED(ring->textures[i].As(&resource)) || FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &ring->handles[i]))) {
          return false;
        }
      }
      if (FAILED(producer5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ring->ready_fence))) || FAILED(ring->ready_fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &ring->fence_handle))) {
        return false;
      }

      auto metadata = valid_bridge_metadata();
      metadata.producer_pid = GetCurrentProcessId();
      metadata.producer_creation_time = creation_time;
      metadata.window = observed.window;
      metadata.adapter_luid = adapter_luid;
      metadata.generation = rings.size() + 1;
      metadata.accepted_consumer_nonce = state->consumer_nonce;
      metadata.source_width = render_width;
      metadata.source_height = render_height;
      metadata.packed_width = render_width * 2;
      metadata.packed_height = render_height;
      metadata.dxgi_format = format;
      metadata.color_transfer = transfer;
      metadata.protocol_version = protocol_version;
      for (std::size_t i = 0; i < protocol::slot_count; ++i) {
        metadata.texture_handles[i] = reinterpret_cast<std::uintptr_t>(ring->handles[i]);
        state->slots[i] = protocol::slot_t {};
        state->slots[i].control = protocol::slot_control(metadata.generation, protocol::slot_state::free);
      }
      metadata.ready_fence_handle = reinterpret_cast<std::uintptr_t>(ring->fence_handle);
      rings.push_back(std::move(ring));
      write_metadata(metadata);
      return true;
    }

    std::array<std::uint32_t, packed_width * height> pixels(std::uint32_t left, std::uint32_t right) {
      std::array<std::uint32_t, packed_width * height> result {};
      for (int y = 0; y < height; ++y) {
        for (int x = 0; x < packed_width; ++x) {
          result[y * packed_width + x] = x < source_width ? left : right;
        }
      }
      return result;
    }

    void publish(std::uint64_t sequence, bool signal = true, float ui_parallax_uv = 0.0f, std::uint32_t cursor_plane_flags = protocol::cursor_plane_present) {
      const auto source_pixels = pixels(0xFF0000FF, 0xFFFF0000);
      publish_pixels(sequence, source_pixels.data(), packed_width * sizeof(std::uint32_t), signal, ui_parallax_uv, cursor_plane_flags);
    }

    // Like the producer, write any free slot of the current generation. The receiver holds the
    // slot of its newest frame and returns a replaced one only after its reads complete, so a
    // free slot may take a few polls to appear.
    void publish_pixels(std::uint64_t sequence, const void *source_pixels, UINT row_pitch, bool signal = true, float ui_parallax_uv = 0.0f, std::uint32_t cursor_plane_flags = protocol::cursor_plane_present) {
      const auto generation = state->metadata.generation;
      const auto free_control = static_cast<LONG64>(protocol::slot_control(generation, protocol::slot_state::free));
      const auto writing_control = static_cast<LONG64>(protocol::slot_control(generation, protocol::slot_state::writing));
      int index = -1;
      const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
      while (index < 0 && bridge_clock_t::now() < deadline) {
        for (int i = 0; i < static_cast<int>(protocol::slot_count) && index < 0; ++i) {
          if (InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&state->slots[i].control), writing_control, free_control) == free_control) {
            index = i;
          }
        }
        if (index < 0) {
          poll();
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
      ASSERT_GE(index, 0) << "No free export slot";
      last_slot = index;
      auto &slot = state->slots[index];
      producer_context->UpdateSubresource(rings.back()->textures[index].Get(), 0, nullptr, source_pixels, row_pitch, 0);
      slot.sequence = sequence;
      LARGE_INTEGER qpc {};
      ASSERT_TRUE(QueryPerformanceCounter(&qpc));
      slot.qpc = qpc.QuadPart;
      slot.cursor_plane_flags = cursor_plane_flags;
      slot.ui_parallax_uv = ui_parallax_uv;
      if (signal) {
        signal_ready(sequence);
      }
      MemoryBarrier();
      InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&slot.control), static_cast<LONG64>(protocol::slot_control(generation, protocol::slot_state::ready)));
    }

    void signal_ready(std::uint64_t sequence) {
      ASSERT_EQ(producer_context4->Signal(rings.back()->ready_fence.Get(), sequence), S_OK);
      producer_context->Flush();
    }

    std::optional<receiver::frame_t> await_frame() {
      const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
      do {
        if (auto frame = poll()) {
          return frame;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } while (bridge_clock_t::now() < deadline);
      return std::nullopt;
    }

    std::optional<receiver::frame_t> await_frame_after(std::uint64_t sequence) {
      const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
      do {
        if (auto frame = poll(); frame && frame->sequence > sequence) {
          return frame;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } while (bridge_clock_t::now() < deadline);
      return std::nullopt;
    }

    bool await_slot(int index, protocol::slot_state expected) {
      const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
      do {
        poll();
        if (protocol::control_state(state->slots[index].control) == expected) {
          return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } while (bridge_clock_t::now() < deadline);
      return false;
    }

    // The receiver consumed the last published slot: it holds a valid frame (`reading`) or
    // returned a malformed one (`free`).
    bool await_consumed() {
      const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
      do {
        poll();
        if (protocol::control_state(state->slots[last_slot].control) != protocol::slot_state::ready) {
          return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } while (bridge_clock_t::now() < deadline);
      return false;
    }

    // Blocks the consumer's GPU queue behind a producer fence value, so reads recorded after
    // this point cannot complete until the test signals it.
    void hold_consumer_reads(std::uint64_t gate) {
      ComPtr<ID3D11Device5> consumer5;
      ComPtr<ID3D11DeviceContext4> consumer_context4;
      ASSERT_EQ(consumer.As(&consumer5), S_OK);
      ASSERT_EQ(consumer_context.As(&consumer_context4), S_OK);
      ASSERT_EQ(consumer5->OpenSharedFence(rings.back()->fence_handle, IID_PPV_ARGS(&consumer_fence)), S_OK);
      ASSERT_EQ(consumer_context4->Wait(consumer_fence.Get(), gate), S_OK);
      copy_gate_value = gate;
      copy_gate_active = true;
    }

    void expect_pixels(ID3D11Texture2D *texture, DXGI_FORMAT expected_format = DXGI_FORMAT_R8G8B8A8_UNORM, std::uint32_t left = 0xFF0000FF, std::uint32_t right = 0xFFFF0000) {
      const auto expected = pixels(left, right);
      expect_pixel_bytes(texture, expected_format, expected.data(), packed_width * sizeof(std::uint32_t));
    }

    void expect_pixel_bytes(ID3D11Texture2D *texture, DXGI_FORMAT expected_format, const void *expected, UINT expected_pitch) {
      D3D11_TEXTURE2D_DESC desc {};
      texture->GetDesc(&desc);
      ASSERT_EQ(desc.Width, packed_width);
      ASSERT_EQ(desc.Height, height);
      ASSERT_EQ(desc.Format, expected_format);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = desc.MiscFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      ASSERT_EQ(consumer->CreateTexture2D(&desc, nullptr, &staging), S_OK);
      consumer_context->CopyResource(staging.Get(), texture);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      ASSERT_EQ(consumer_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), S_OK);
      for (int row = 0; row < height; ++row) {
        EXPECT_EQ(std::memcmp(static_cast<std::uint8_t *>(mapped.pData) + row * mapped.RowPitch, static_cast<const std::uint8_t *>(expected) + row * expected_pitch, expected_pitch), 0);
      }
      consumer_context->Unmap(staging.Get(), 0);
    }

    ComPtr<ID3D11Device> producer, consumer;
    ComPtr<ID3D11Device5> producer5;
    ComPtr<ID3D11DeviceContext> producer_context, consumer_context;
    ComPtr<ID3D11DeviceContext4> producer_context4;
    std::vector<std::unique_ptr<shared_ring_t>> rings;
    HANDLE mapping = nullptr;
    protocol::shared_state_t *state = nullptr;
    std::uint64_t creation_time = 0, adapter_luid = 0;
    platf::foreground_window::observation_t observed;
    std::unique_ptr<receiver::receiver_t> bridge;
    bool copy_gate_active = false;
    std::uint64_t copy_gate_value = 0;
    ComPtr<ID3D11Fence> consumer_fence;
    int last_slot = 0;
  };
}  // namespace

TEST_F(ReShadeBridgeGpu, WritesItsStrengthForItsOwnNonceAndFollowsAChangeWithoutANewConnection) {
  // SetUp's first poll declared this receiver. It asked for no strength, so the game's stays.
  const auto nonce = state->consumer_nonce;
  ASSERT_NE(nonce, 0u);
  EXPECT_EQ(state->strength_nonce, nonce);
  EXPECT_EQ(state->consumer_strength_milli, 0u);
  EXPECT_EQ(protocol::answered_strength_scale(nonce, state->strength_nonce, state->consumer_strength_milli), 1.f);

  bridge->set_depth({6.25f, 0.f});
  EXPECT_EQ(state->consumer_nonce, nonce);
  EXPECT_EQ(state->consumer_strength_milli, 2500u);
  EXPECT_EQ(protocol::answered_strength_scale(nonce, state->strength_nonce, state->consumer_strength_milli), 2500.f / 1750.f);
  // Both ends count together, over the whole range. A flat setting asks for the smallest strength:
  // zero would ask for nothing and show the game's own.
  struct {
    stereo_depth::setting_t setting;
    std::uint32_t milli;
  } const cases[] {
    {{5.f, 0.f}, 2000u}, {{4.f, 1.f}, 2000u}, {{4.9f, 3.1f}, 3200u}, {{8.f, 0.f}, 3200u}, {{12.f, 0.f}, 4800u}, {{8.9f, 3.1f}, 4800u}, {{1.f, 0.f}, 400u}, {{0.f, 3.1f}, 1240u}, {{0.1f, 0.f}, 40u}, {{0.f, 0.f}, 1u},
  };
  for (const auto &[setting, milli] : cases) {
    bridge->set_depth(setting);
    EXPECT_EQ(state->consumer_strength_milli, milli) << setting.front << " in front, " << setting.behind << " behind";
    EXPECT_EQ(protocol::answered_volume(nonce, protocol::read_strength(*state)), 100u);
    // The add-on is exactly flat at 0 and nowhere else.
    EXPECT_EQ(protocol::answered_strength_scale(nonce, state->strength_nonce, state->consumer_strength_milli) == 0.f, setting.total() == 0.f) << milli;
  }

  // A value another writer left behind is put right by the next frame's call.
  bridge->set_depth({5.f, 0.f});
  state->consumer_strength_milli = 1234;
  bridge->set_depth({5.f, 0.f});
  EXPECT_EQ(state->consumer_strength_milli, 2000u);

  // A replaced receiver leaves the other's request alone.
  state->strength_nonce = nonce + 1;
  state->consumer_strength_milli = 1800;
  bridge->set_depth({6.25f, 0.f});
  EXPECT_EQ(state->consumer_strength_milli, 1800u);
  state->strength_nonce = nonce;
  EXPECT_EQ(state->consumer_nonce, nonce);
}

TEST_F(ReShadeBridgeGpu, AdvertisesPqBeforeItsNonceAndImportsAPqGeneration) {
  // SetUp's first poll wrote the request: capabilities and protocol, their nonce, then consumer_nonce.
  EXPECT_EQ(state->consumer_capabilities, protocol::consumer_accepts_pq);
  EXPECT_EQ(state->consumer_protocol, protocol::version);
  EXPECT_EQ(state->capability_nonce, state->consumer_nonce);
  EXPECT_EQ(protocol::answered_capabilities(state->consumer_nonce, state->capability_nonce, state->consumer_capabilities), protocol::consumer_accepts_pq);
  EXPECT_EQ(protocol::answered_protocol(state->consumer_nonce, state->capability_nonce, state->consumer_protocol), protocol::version);

  // A generation declaring protocol 4, whose layout is the same, is never presented.
  ASSERT_TRUE(new_generation(DXGI_FORMAT_R10G10B10A2_UNORM, protocol::transfer::pq, source_width, height, protocol::version - 1));
  const auto codes = pixels(0xC00003FF, 0xFFF00000);
  publish_pixels(1, codes.data(), packed_width * sizeof(std::uint32_t));
  for (int i = 0; i < 20; ++i) {
    EXPECT_FALSE(poll());
  }

  ASSERT_TRUE(new_generation(DXGI_FORMAT_R10G10B10A2_UNORM, protocol::transfer::pq));
  publish_pixels(1, codes.data(), packed_width * sizeof(std::uint32_t));
  const auto frame = await_frame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->transfer, receiver::transfer_e::pq);
  EXPECT_FALSE(frame->linear);
  expect_pixels(frame->texture, DXGI_FORMAT_R10G10B10A2_UNORM, 0xC00003FF, 0xFFF00000);
}

TEST_F(ReShadeBridgeGpu, AdvertisesAnHdr10StreamOnlyUnderTheNonceItRequests) {
  const auto first_nonce = state->consumer_nonce;
  ASSERT_EQ(state->consumer_capabilities, protocol::consumer_accepts_pq);

  // Unchanged capabilities keep the connection.
  bridge->set_stream_pq(false);
  EXPECT_EQ(state->consumer_nonce, first_nonce);

  // An HDR stream withdraws the old request and makes a new one with both bits under a new nonce.
  bridge->set_stream_pq(true);
  EXPECT_EQ(state->consumer_nonce, 0u);
  EXPECT_FALSE(poll());
  ASSERT_NE(state->consumer_nonce, 0u);
  EXPECT_NE(state->consumer_nonce, first_nonce);
  const auto both = protocol::consumer_accepts_pq | protocol::consumer_stream_pq;
  EXPECT_EQ(state->consumer_capabilities, both);
  EXPECT_EQ(state->capability_nonce, state->consumer_nonce);
  EXPECT_EQ(protocol::answered_capabilities(state->consumer_nonce, state->capability_nonce, state->consumer_capabilities), both);
  // The previous consumer's answer never carries the new bits.
  EXPECT_EQ(protocol::answered_capabilities(first_nonce, state->capability_nonce, state->consumer_capabilities), 0u);

  // A producer answering the new nonce with PQ (an scRGB game packed for the HDR10 stream) presents.
  ASSERT_TRUE(new_generation(DXGI_FORMAT_R10G10B10A2_UNORM, protocol::transfer::pq));
  const auto codes = pixels(0xC00003FF, 0xFFF00000);
  publish_pixels(1, codes.data(), packed_width * sizeof(std::uint32_t));
  const auto frame = await_frame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->transfer, receiver::transfer_e::pq);
  expect_pixels(frame->texture, DXGI_FORMAT_R10G10B10A2_UNORM, 0xC00003FF, 0xFFF00000);
}

TEST_F(ReShadeBridgeGpu, ConvertsFromTheHeldSlotAndReturnsItOnlyAfterItsReadsComplete) {
  publish(1, false, 0.007f);
  const int first_slot = last_slot;
  const auto started = bridge_clock_t::now();
  for (int i = 0; i < 20; ++i) {
    EXPECT_FALSE(poll());
  }
  EXPECT_LT(bridge_clock_t::now() - started, std::chrono::milliseconds(500));
  EXPECT_EQ(protocol::control_state(state->slots[first_slot].control), protocol::slot_state::ready);
  signal_ready(1);
  const auto frame = await_frame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->sequence, 1u);
  EXPECT_EQ(frame->ui_parallax_uv, 0.007f);
  EXPECT_FALSE(frame->linear);
  EXPECT_EQ(frame->transfer, receiver::transfer_e::srgb);
  EXPECT_NE(frame->timestamp, bridge_clock_t::time_point {});
  // No private copy: the frame is the shared slot itself, held while it is the newest frame.
  // Repeat conversions keep reading it, and the producer cannot reclaim it.
  for (int i = 0; i < 20; ++i) {
    const auto retained = poll();
    ASSERT_TRUE(retained);
    EXPECT_EQ(retained->sequence, frame->sequence);
    EXPECT_EQ(retained->texture, frame->texture);
    EXPECT_EQ(retained->view, frame->view);
    EXPECT_EQ(retained->ui_parallax_uv, frame->ui_parallax_uv);
    EXPECT_EQ(protocol::control_state(state->slots[first_slot].control), protocol::slot_state::reading);
  }
  expect_pixels(frame->texture);

  // A read recorded before the replacement is gated on the consumer GPU. The replaced slot must
  // stay `reading` until that read has completed, then return to the producer without a wait.
  hold_consumer_reads(100);
  const auto gated = pixels(0xFF00FF00, 0xFF00FF00);
  publish_pixels(2, gated.data(), packed_width * sizeof(std::uint32_t), false);
  const int second_slot = last_slot;
  EXPECT_NE(second_slot, first_slot);
  signal_ready(2);
  const auto replacing = bridge_clock_t::now();
  auto second = await_frame_after(1);
  ASSERT_TRUE(second);
  for (int i = 0; i < 20; ++i) {
    second = poll();
    ASSERT_TRUE(second);
    EXPECT_EQ(second->sequence, 2u);
    EXPECT_EQ(protocol::control_state(state->slots[first_slot].control), protocol::slot_state::reading);
  }
  EXPECT_LT(bridge_clock_t::now() - replacing, std::chrono::milliseconds(500));
  EXPECT_NE(second->texture, frame->texture);
  EXPECT_EQ(protocol::control_state(state->slots[second_slot].control), protocol::slot_state::reading);
  signal_ready(100);
  copy_gate_active = false;
  ASSERT_TRUE(await_slot(first_slot, protocol::slot_state::free));
  EXPECT_EQ(protocol::control_state(state->slots[second_slot].control), protocol::slot_state::reading);
  expect_pixels(second->texture, DXGI_FORMAT_R8G8B8A8_UNORM, 0xFF00FF00, 0xFF00FF00);

  // A frame dropped by a transient metadata replacement is not presented again, but its slot
  // stays held until a newer frame replaces it.
  InterlockedIncrement(reinterpret_cast<volatile LONG *>(&state->metadata_sequence));
  EXPECT_FALSE(poll());
  InterlockedIncrement(reinterpret_cast<volatile LONG *>(&state->metadata_sequence));
  EXPECT_FALSE(poll());
  EXPECT_EQ(protocol::control_state(state->slots[second_slot].control), protocol::slot_state::reading);
  publish(3, false);  // The gate already completed fence value 100.
  const auto third = await_frame();
  ASSERT_TRUE(third);
  EXPECT_EQ(third->sequence, 3u);
  ASSERT_TRUE(await_slot(second_slot, protocol::slot_state::free));
}

// While the host encodes one frame it must not also keep the frame before it: the producer then
// had one slot for every Present of that encode. A conversion marks its reads recorded; once they
// completed, the claim that replaces its frame returns that slot at once.
TEST_F(ReShadeBridgeGpu, ClaimReturnsTheReplacedSlotOnceItsRecordedReadsCompleted) {
  ComPtr<ID3D11Texture2D> scratch;
  {
    D3D11_TEXTURE2D_DESC desc {};
    rings.back()->textures[0]->GetDesc(&desc);
    desc.MiscFlags = 0;
    ASSERT_EQ(consumer->CreateTexture2D(&desc, nullptr, &scratch), S_OK);
  }
  const auto await_consumer_idle = [this]() {
    const D3D11_QUERY_DESC desc {D3D11_QUERY_EVENT, 0};
    ComPtr<ID3D11Query> idle;
    ASSERT_EQ(consumer->CreateQuery(&desc, &idle), S_OK);
    consumer_context->End(idle.Get());
    const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
    while (consumer_context->GetData(idle.Get(), nullptr, 0, 0) == S_FALSE && bridge_clock_t::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(consumer_context->GetData(idle.Get(), nullptr, 0, 0), S_OK);
  };
  const auto slot_state = [this](int index) {
    return protocol::control_state(state->slots[index].control);
  };
  // One conversion's poll once the producer fence passed `sequence`: it claims that frame.
  const auto claim = [this](std::uint64_t sequence) {
    const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
    while (rings.back()->ready_fence->GetCompletedValue() < sequence && bridge_clock_t::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto frame = poll();
    EXPECT_TRUE(frame && frame->sequence == sequence);
    return frame;
  };

  publish(1);
  const auto first = await_frame();
  ASSERT_TRUE(first);
  const int first_slot = last_slot;
  consumer_context->CopyResource(scratch.Get(), first->texture);  // The conversion's read.
  bridge->reads_recorded();
  await_consumer_idle();
  publish(2);
  const auto second = claim(2);
  ASSERT_TRUE(second);
  const int second_slot = last_slot;
  // Returned by the claim itself: no later poll or retire() ran.
  EXPECT_EQ(slot_state(first_slot), protocol::slot_state::free);
  EXPECT_EQ(slot_state(second_slot), protocol::slot_state::reading);

  // Recorded reads that have not completed at the claim keep the slot until they do.
  hold_consumer_reads(100);
  consumer_context->CopyResource(scratch.Get(), second->texture);
  bridge->reads_recorded();
  publish(3);
  const auto third = claim(3);
  ASSERT_TRUE(third);
  const int third_slot = last_slot;
  for (int i = 0; i < 20; ++i) {
    bridge->retire();
    ASSERT_TRUE(poll());
    EXPECT_EQ(slot_state(second_slot), protocol::slot_state::reading);
  }
  signal_ready(100);
  copy_gate_active = false;
  ASSERT_TRUE(await_slot(second_slot, protocol::slot_state::free));

  // A frame polled again after its reads were marked may be read again; those reads count too.
  bridge->reads_recorded();
  await_consumer_idle();
  ASSERT_TRUE(poll());
  hold_consumer_reads(200);
  consumer_context->CopyResource(scratch.Get(), third->texture);
  publish(4, false);  // The gate's value 100 already covers sequence 4.
  ASSERT_TRUE(claim(4));
  EXPECT_EQ(slot_state(third_slot), protocol::slot_state::reading);
  for (int i = 0; i < 20; ++i) {
    bridge->retire();
    ASSERT_TRUE(poll());
    EXPECT_EQ(slot_state(third_slot), protocol::slot_state::reading);
  }
  signal_ready(200);
  copy_gate_active = false;
  ASSERT_TRUE(await_slot(third_slot, protocol::slot_state::free));
}

// With two encoder pictures in flight the next claim can come while the previous conversion's GPU
// work still runs (queued behind the game's), and the encode loop then sleeps to its next poll
// target. The replaced slot must return to the producer when those reads complete, not at the
// owner's next poll, submission or retire().
TEST_F(ReShadeBridgeGpu, ReturnsAReplacedSlotWhenItsReadsCompleteWithoutAnotherCall) {
  ComPtr<ID3D11Texture2D> scratch;
  {
    D3D11_TEXTURE2D_DESC desc {};
    rings.back()->textures[0]->GetDesc(&desc);
    desc.MiscFlags = 0;
    ASSERT_EQ(consumer->CreateTexture2D(&desc, nullptr, &scratch), S_OK);
  }
  const auto slot_state = [this](int index) {
    return protocol::control_state(state->slots[index].control);
  };
  // Without any receiver call: only its read-fence wait can return the slot.
  const auto await_free = [&](int index) {
    const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
    while (slot_state(index) != protocol::slot_state::free && bridge_clock_t::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return slot_state(index) == protocol::slot_state::free;
  };

  publish(1);
  const auto first = await_frame();
  ASSERT_TRUE(first);
  const int first_slot = last_slot;
  hold_consumer_reads(100);
  consumer_context->CopyResource(scratch.Get(), first->texture);  // The conversion's read.
  bridge->reads_recorded();
  publish(2, false);
  signal_ready(2);
  const auto second = await_frame_after(1);
  ASSERT_TRUE(second);
  const int second_slot = last_slot;
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(slot_state(first_slot), protocol::slot_state::reading);  // Its read is still gated.
  signal_ready(100);
  copy_gate_active = false;
  EXPECT_TRUE(await_free(first_slot));
  EXPECT_EQ(slot_state(second_slot), protocol::slot_state::reading);

  // A frame polled again after reads_recorded() may be read again: its claim signals a value
  // after those reads too, and that value returns the slot.
  bridge->reads_recorded();
  ASSERT_TRUE(poll());
  hold_consumer_reads(200);
  consumer_context->CopyResource(scratch.Get(), second->texture);
  publish(3, false);  // The gate's value 100 already covers sequence 3.
  ASSERT_TRUE(await_frame_after(2));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(slot_state(second_slot), protocol::slot_state::reading);
  signal_ready(200);
  copy_gate_active = false;
  EXPECT_TRUE(await_free(second_slot));
}

TEST_F(ReShadeBridgeGpu, WakesWhenTheExportFenceCompletesAndRetiresWithoutAnotherPoll) {
  struct event_t {
    HANDLE value = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    ~event_t() {
      if (value) {
        CloseHandle(value);
      }
    }
  } woken;
  ASSERT_NE(woken.value, nullptr);
  bridge->set_frame_wake([event = woken.value]() {
    SetEvent(event);
  });
  EXPECT_FALSE(bridge->frame_wake_active());
  // Not live yet: the generation published since the last poll is a change worth a conversion.
  EXPECT_TRUE(bridge->frame_pending());
  EXPECT_FALSE(poll());
  EXPECT_FALSE(bridge->frame_held());
  // Nothing changed since: the owner does not poll at stream cadence (captures and keepalives do).
  EXPECT_FALSE(bridge->frame_pending());

  publish(1);
  const auto first = await_frame();
  ASSERT_TRUE(first);
  const int first_slot = last_slot;
  EXPECT_TRUE(bridge->frame_wake_active());
  EXPECT_TRUE(bridge->frame_held());
  EXPECT_FALSE(bridge->frame_pending());
  WaitForSingleObject(woken.value, 0);  // Drop a wake for the frame just polled, if any.

  // A ready slot whose GPU work has not completed neither wakes nor reads as pending.
  publish(2, false);
  EXPECT_EQ(WaitForSingleObject(woken.value, 50), static_cast<DWORD>(WAIT_TIMEOUT));
  EXPECT_FALSE(bridge->frame_pending());
  signal_ready(2);
  ASSERT_EQ(WaitForSingleObject(woken.value, 2000), static_cast<DWORD>(WAIT_OBJECT_0));
  EXPECT_TRUE(bridge->frame_pending());
  const auto second = poll();
  ASSERT_TRUE(second);
  EXPECT_EQ(second->sequence, 2u);
  EXPECT_FALSE(bridge->frame_pending());
  // Polling found the first frame (no wake was armed to report it); a wake reported the second
  // before its claim. Nothing has taken the counts yet, so that claim was not timed.
  const auto untimed = bridge->take_wake_counts();
  EXPECT_EQ(untimed.claims, 2u);
  EXPECT_GE(untimed.wakes, 1u);
  EXPECT_EQ(untimed.claims_before_wake, 1u);
  EXPECT_EQ(untimed.claims_after_wake, 0u);
  EXPECT_EQ(untimed.wake_to_claim_max, std::chrono::nanoseconds::zero());

  // The replaced slot returns once its reads complete (nothing read it here, so its read-fence
  // value completes at once), without another poll or retire().
  const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
  while (protocol::control_state(state->slots[first_slot].control) != protocol::slot_state::free && bridge_clock_t::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(protocol::control_state(state->slots[first_slot].control), protocol::slot_state::free);

  // Each completion re-arms the wake for the next frame.
  publish(3);
  ASSERT_EQ(WaitForSingleObject(woken.value, 2000), static_cast<DWORD>(WAIT_OBJECT_0));
  EXPECT_TRUE(bridge->frame_pending());
  const auto third = poll();
  ASSERT_TRUE(third);
  EXPECT_EQ(third->sequence, 3u);
  EXPECT_FALSE(bridge->frame_pending());
  // Taking the counts started the timing: this claim is timed from its wake.
  const auto timed = bridge->take_wake_counts();
  EXPECT_EQ(timed.claims, 1u);
  EXPECT_GE(timed.wakes, 1u);
  EXPECT_EQ(timed.claims_before_wake, 0u);
  EXPECT_EQ(timed.claims_after_wake, 1u);

  // A metadata replacement is a pending change even without a fence advance.
  InterlockedIncrement(reinterpret_cast<volatile LONG *>(&state->metadata_sequence));
  InterlockedIncrement(reinterpret_cast<volatile LONG *>(&state->metadata_sequence));
  EXPECT_TRUE(bridge->frame_pending());
  ASSERT_TRUE(poll());
  EXPECT_FALSE(bridge->frame_pending());

  // A new generation re-arms on its own fence.
  ASSERT_TRUE(new_generation());
  EXPECT_TRUE(bridge->frame_pending());
  publish(1);
  const auto replaced = await_frame();
  ASSERT_TRUE(replaced);
  EXPECT_TRUE(bridge->frame_wake_active());
  WaitForSingleObject(woken.value, 0);
  publish(2);
  ASSERT_EQ(WaitForSingleObject(woken.value, 2000), static_cast<DWORD>(WAIT_OBJECT_0));
  EXPECT_TRUE(bridge->frame_pending());  // Not a leftover signal of the released fence.
}

TEST_F(ReShadeBridgeGpu, AStoppedExportLeavesNoPendingFrameAndNoOpenRing) {
  // The game renders faster than the stream converts: the fence passes both frames at once, the
  // receiver takes the newer one and the older one stays ready in its slot.
  publish(1, false);
  const int skipped_slot = last_slot;
  publish(2);
  auto frame = await_frame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->sequence, 2u);
  EXPECT_EQ(protocol::control_state(state->slots[skipped_slot].control), protocol::slot_state::ready);
  const ComPtr<ID3D11Texture2D> texture = frame->texture;
  frame.reset();

  // The bare identity, which a producer publishes when it stops exporting.
  protocol::metadata_t identity;
  identity.producer_pid = GetCurrentProcessId();
  identity.producer_creation_time = creation_time;
  write_metadata(identity);
  EXPECT_TRUE(bridge->frame_pending());
  EXPECT_FALSE(poll());
  EXPECT_FALSE(bridge->frame_held());
  // The skipped frame is no reason to convert, and the reference taken above is the last one.
  EXPECT_FALSE(bridge->frame_pending());
  texture->AddRef();
  EXPECT_EQ(texture->Release(), 1u);

  // The request stays, and the export that answers it next is a new generation.
  ASSERT_TRUE(new_generation());
  EXPECT_TRUE(bridge->frame_pending());
  publish(1);
  const auto returned = await_frame();
  ASSERT_TRUE(returned);
  EXPECT_EQ(returned->sequence, 1u);
  expect_pixels(returned->texture);
}

TEST_F(ReShadeBridgeGpu, ARingThatEndsBeforeItIsOpenedIsNoFailure) {
  // The receiver asks about a child window between reading the metadata and opening the handles.
  namespace owner = ::reshade_bridge::window_owner;
  constexpr std::uint64_t child = 0x2468;
  const owner::rect_t source {source_rect.left, source_rect.top, source_rect.right, source_rect.bottom};
  owner::chain_t chain;
  chain.count = 2;
  chain.complete = chain.visible = true;
  chain.links[0] = {child, GetCurrentProcessId(), source, true, false};
  chain.links[1] = {observed.window, GetCurrentProcessId(), source, true, false};
  protocol::metadata_t identity;
  identity.producer_pid = GetCurrentProcessId();
  identity.producer_creation_time = creation_time;
  bool export_stops = false;
  bridge = std::make_unique<receiver::receiver_t>(consumer.Get(), consumer_context.Get(), [this]() {
    return observed;
  }, [&](std::uint64_t) {
    if (export_stops) {
      // The producer's order: its bare identity first, then the ring's handles close.
      write_metadata(identity);
      rings.back().reset();
    }
    return chain;
  });
  const auto child_generation = [&]() {
    ASSERT_TRUE(new_generation());
    auto metadata = state->metadata;
    metadata.window = child;
    write_metadata(metadata);
  };
  EXPECT_FALSE(poll());
  const auto nonce = state->consumer_nonce;
  ASSERT_NE(nonce, 0u);
  child_generation();
  export_stops = true;
  EXPECT_FALSE(poll());
  export_stops = false;
  // The request stands, and the next export connects at once instead of after the 2 s pause.
  EXPECT_EQ(state->consumer_nonce, nonce);
  child_generation();
  publish(1);
  EXPECT_TRUE(await_frame());

  // Handles that cannot be opened while their ring is still the published one do withdraw it.
  child_generation();
  auto closed = state->metadata;
  rings.back().reset();
  write_metadata(closed);
  EXPECT_FALSE(poll());
  EXPECT_EQ(state->consumer_nonce, 0u);
}

TEST_F(ReShadeBridgeGpu, StatusObservesTheForegroundSourceWithoutAttaching) {
  // A status observer withdraws an earlier consumer connection instead of keeping the ring alive.
  ASSERT_NE(state->consumer_nonce, 0u);
  ASSERT_TRUE(bridge->status(source_rect, packed_width, height));
  EXPECT_EQ(state->consumer_nonce, 0u);

  // Without a consumer the producer publishes only its source description, and no ring.
  bridge = make_receiver();
  state->capability_nonce = 0;
  state->consumer_capabilities = 0;
  auto source = state->metadata;
  source.generation = 0;
  source.accepted_consumer_nonce = 0;
  source.ready_fence_handle = 0;
  for (auto &handle : source.texture_handles) {
    handle = 0;
  }
  write_metadata(source);
  for (int i = 0; i < 5; ++i) {
    const auto observed_source = bridge->status(source_rect, packed_width, height);
    ASSERT_TRUE(observed_source);
    EXPECT_EQ(observed_source->producer_process_id, GetCurrentProcessId());
    EXPECT_EQ(observed_source->producer_creation_time, creation_time);
    EXPECT_EQ(observed_source->resource_generation, 0u);
  }
  EXPECT_EQ(state->consumer_nonce, 0u);
  EXPECT_EQ(state->capability_nonce, 0u);
  EXPECT_EQ(state->consumer_capabilities, 0u);

  // The eyes fit under poll()'s rules: same aspect scales, another aspect is fitted into half of
  // each eye, and a fit under half of an eye is refused.
  EXPECT_TRUE(bridge->status(source_rect, packed_width * 2, height * 2));
  EXPECT_TRUE(bridge->status(source_rect, packed_width, height * 2));
  EXPECT_FALSE(bridge->status(source_rect, packed_width, height * 3));

  // Another adapter, another foreground window, or the bare identity of a stopped producer.
  auto elsewhere = source;
  elsewhere.adapter_luid ^= 1;
  write_metadata(elsewhere);
  EXPECT_FALSE(bridge->status(source_rect, packed_width, height));
  write_metadata(source);
  observed.window = 0x777;
  EXPECT_FALSE(bridge->status(source_rect, packed_width, height));
  observed.window = source.window;
  EXPECT_TRUE(bridge->status(source_rect, packed_width, height));
  protocol::metadata_t identity;
  identity.producer_pid = source.producer_pid;
  identity.producer_creation_time = source.producer_creation_time;
  identity.window = source.window;
  write_metadata(identity);
  EXPECT_FALSE(bridge->status(source_rect, packed_width, height));
  EXPECT_EQ(state->consumer_nonce, 0u);
}

TEST_F(ReShadeBridgeGpu, TheProducersWordIsReadWithoutAttaching) {
  using word = protocol::own_stereo_e;
  bridge.reset();
  // The bare identity, as before the game's first picture.
  protocol::metadata_t identity;
  identity.producer_pid = GetCurrentProcessId();
  identity.producer_creation_time = creation_time;
  write_metadata(identity);
  const auto said = [&](std::uint64_t created) {
    return receiver::own_stereo(GetCurrentProcessId(), created);
  };
  state->own_stereo = static_cast<std::uint32_t>(word::no_picture);
  EXPECT_EQ(said(creation_time), word::no_picture);
  EXPECT_EQ(state->consumer_nonce, 0u);
  // An earlier process of this id, another protocol, and a process without the add-on.
  EXPECT_EQ(said(creation_time + 1), std::nullopt);
  identity.protocol_version = protocol::version + 1;
  write_metadata(identity);
  EXPECT_EQ(said(creation_time), std::nullopt);
  EXPECT_EQ(receiver::own_stereo(0x7ffffff1u, creation_time), std::nullopt);
}

TEST_F(ReShadeBridgeGpu, RequestsNoExportOfAGameTheHostConvertsUntilItsOwn3dIsShown) {
  using word = protocol::own_stereo_e;
  const auto convert = [&](bool converted) {
    platf::game3d::text_hook::set_converted(GetCurrentProcessId(), creation_time, converted);
  };
  const auto connect = [&](word said) {
    state->own_stereo = static_cast<std::uint32_t>(said);
    poll();
    ASSERT_NE(state->consumer_nonce, 0u);
    ASSERT_TRUE(new_generation());
    publish(1);
    ASSERT_TRUE(await_frame());
  };
  // A game nobody converts, and an add-on from before the word, keep their export.
  connect(word::no_3d);
  EXPECT_TRUE(poll());
  convert(true);
  state->own_stereo = static_cast<std::uint32_t>(word::unsaid);
  EXPECT_TRUE(poll());
  for (const auto said : {word::no_picture, word::no_3d, word::too_large, word::off}) {
    SCOPED_TRACE(static_cast<int>(said));
    state->own_stereo = static_cast<std::uint32_t>(said);
    write_metadata(state->metadata);
    EXPECT_FALSE(poll());
    EXPECT_EQ(state->consumer_nonce, 0u);
    EXPECT_FALSE(bridge->frame_held());
    // A still picture is not converted again and again for it.
    EXPECT_FALSE(bridge->frame_pending());
    // Asked for again while the host still converts, and taken once it is there.
    connect(word::shown);
  }
  convert(false);
}

TEST_F(ReShadeBridgeGpu, RequestsNoRingForEyesItCannotFit) {
  // A fresh receiver against a producer that describes only its source (generation zero): a stream
  // whose eyes would show less than half of each eye writes no nonce, so the producer allocates no
  // ring and packs nothing.
  bridge = make_receiver();
  state->consumer_nonce = 0;
  state->capability_nonce = 0;
  state->consumer_capabilities = 0;
  auto source = state->metadata;
  source.generation = 0;
  source.accepted_consumer_nonce = 0;
  source.ready_fence_handle = 0;
  for (auto &handle : source.texture_handles) {
    handle = 0;
  }
  write_metadata(source);
  for (int i = 0; i < 3; ++i) {
    EXPECT_FALSE(bridge->poll(source_rect, packed_width, height * 3));
    EXPECT_FALSE(bridge->frame_pending());
  }
  EXPECT_EQ(state->consumer_nonce, 0u);
  EXPECT_EQ(state->capability_nonce, 0u);
  // Another aspect that fits half of each eye requests a ring like the same aspect.
  EXPECT_FALSE(bridge->poll(source_rect, packed_width, height * 2));
  const auto requested = state->consumer_nonce;
  EXPECT_NE(requested, 0u);
  ASSERT_TRUE(new_generation());
  publish(1);
  // It receives the authored eyes; the converter fits them into the stream's eyes.
  std::optional<receiver::frame_t> fitted;
  for (const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2); !fitted && bridge_clock_t::now() < deadline;) {
    fitted = bridge->poll(source_rect, packed_width, height * 2);
  }
  ASSERT_TRUE(fitted);
  D3D11_TEXTURE2D_DESC fitted_desc {};
  fitted->texture->GetDesc(&fitted_desc);
  EXPECT_EQ(fitted_desc.Width, UINT(packed_width));
  EXPECT_EQ(fitted_desc.Height, UINT(height));
  EXPECT_EQ(state->consumer_nonce, requested);
  // A live generation that stops fitting is withdrawn once; fitting again asks under a new nonce.
  EXPECT_FALSE(bridge->poll(source_rect, packed_width, height * 3));
  EXPECT_EQ(state->consumer_nonce, 0u);
  EXPECT_FALSE(bridge->frame_held());
  EXPECT_FALSE(poll());
  EXPECT_NE(state->consumer_nonce, 0u);
  EXPECT_NE(state->consumer_nonce, requested);
}

TEST_F(ReShadeBridgeGpu, KeepsCursorPlaneWithItsFrameAcrossPendingInvalidAndReplacedExports) {
  publish(1, true, 0.006f);
  const auto first = await_frame();
  ASSERT_TRUE(first);
  ASSERT_TRUE(await_consumed());
  EXPECT_EQ(first->sequence, 1u);
  EXPECT_EQ(first->ui_parallax_uv, 0.006f);

  publish(2, false, 0.012f);
  for (int i = 0; i < 20; ++i) {
    const auto retained = poll();
    ASSERT_TRUE(retained);
    EXPECT_EQ(retained->sequence, first->sequence);
    EXPECT_EQ(retained->ui_parallax_uv, first->ui_parallax_uv);
  }
  EXPECT_EQ(protocol::control_state(state->slots[last_slot].control), protocol::slot_state::ready);
  signal_ready(2);
  ASSERT_TRUE(await_consumed());
  const auto second = poll();
  ASSERT_TRUE(second);
  EXPECT_EQ(second->sequence, 2u);
  EXPECT_EQ(second->ui_parallax_uv, 0.012f);

  // Invalid metadata must not advance either the retained pixels or their cursor plane.
  const auto invalid_pixels = pixels(0xFF00FF00, 0xFF00FF00);
  publish_pixels(3, invalid_pixels.data(), packed_width * sizeof(std::uint32_t), true, std::numeric_limits<float>::quiet_NaN());
  ASSERT_TRUE(await_consumed());
  EXPECT_EQ(protocol::control_state(state->slots[last_slot].control), protocol::slot_state::free);
  const auto after_invalid = poll();
  ASSERT_TRUE(after_invalid);
  EXPECT_EQ(after_invalid->sequence, second->sequence);
  EXPECT_EQ(after_invalid->ui_parallax_uv, second->ui_parallax_uv);
  expect_pixels(after_invalid->texture);

  publish(4, true, -0.004f);
  ASSERT_TRUE(await_consumed());
  const auto recovered = poll();
  ASSERT_TRUE(recovered);
  EXPECT_EQ(recovered->sequence, 4u);
  EXPECT_EQ(recovered->ui_parallax_uv, -0.004f);

  ASSERT_TRUE(new_generation());
  publish(1);
  const auto replacement = await_frame();
  ASSERT_TRUE(replacement);
  EXPECT_NE(replacement->resource_generation, recovered->resource_generation);
  EXPECT_EQ(replacement->sequence, 1u);
  EXPECT_EQ(replacement->ui_parallax_uv, 0.0f);
}

TEST_F(ReShadeBridgeGpu, ConvertsFromEveryOneOfTheFourSlots) {
  // The live FG-on ring needs all four at once: the held frame, the replaced one still being read,
  // the next frame and a queued write. Each slot's own texture carries its own frame.
  const auto generation = state->metadata.generation;
  for (std::uint32_t k = 0; k < protocol::slot_count; ++k) {
    const auto index = protocol::slot_count - 1 - k;  // The fourth slot first.
    const std::uint32_t left = 0xFF000000u | (0x40u * (k + 1)), right = 0xFF000000u | ((0x40u * (k + 1)) << 8);
    const auto source = pixels(left, right);
    auto &slot = state->slots[index];
    ASSERT_EQ(slot.control, protocol::slot_control(generation, protocol::slot_state::free));
    producer_context->UpdateSubresource(rings.back()->textures[index].Get(), 0, nullptr, source.data(), packed_width * sizeof(std::uint32_t), 0);
    slot.sequence = k + 1;
    slot.cursor_plane_flags = protocol::cursor_plane_present;
    signal_ready(k + 1);
    MemoryBarrier();
    InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&slot.control), static_cast<LONG64>(protocol::slot_control(generation, protocol::slot_state::ready)));
    const auto frame = await_frame_after(k);
    ASSERT_TRUE(frame) << index;
    EXPECT_EQ(frame->sequence, k + 1);
    EXPECT_EQ(protocol::control_state(slot.control), protocol::slot_state::reading);
    expect_pixels(frame->texture, DXGI_FORMAT_R8G8B8A8_UNORM, left, right);
  }
}

TEST_F(ReShadeBridgeGpu, RefusesAnAddOnOfAnotherProtocolByNameWithoutWritingItsMapping) {
  // Replace the fixture's producer mapping with one an add-on of another release created.
  bridge.reset();
  UnmapViewOfFile(state);
  CloseHandle(mapping);
  state = nullptr;
  const auto name = std::wstring(protocol::mapping_prefix) + std::to_wstring(GetCurrentProcessId());
  const auto earlier = [&](std::uint32_t bytes, std::uint32_t protocol_version, std::uint32_t metadata_bytes) {
    if (state) {
      UnmapViewOfFile(state);
      CloseHandle(mapping);
    }
    mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, bytes, name.c_str());
    ASSERT_NE(mapping, nullptr);
    auto *view = static_cast<std::uint8_t *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, bytes));
    ASSERT_NE(view, nullptr);
    state = reinterpret_cast<protocol::shared_state_t *>(view);
    // The header every protocol shares; the rest is that release's layout, never read.
    std::memset(view, 0x5A, bytes);
    const std::uint32_t sequence = 2;
    const std::uint64_t nonce = 0;
    const auto signature = protocol::magic;
    const auto pid = static_cast<std::uint32_t>(GetCurrentProcessId());
    std::memcpy(view + 0, &sequence, 4);
    std::memcpy(view + 4, &bytes, 4);
    std::memcpy(view + 8, &nonce, 8);
    std::memcpy(view + 16, &signature, 8);
    std::memcpy(view + 24, &protocol_version, 4);
    std::memcpy(view + 28, &metadata_bytes, 4);
    std::memcpy(view + 32, &pid, 4);
  };
  for (const auto &[bytes, protocol_version, metadata_bytes] : {
         std::array<std::uint32_t, 3> {384, 2, 120},  // Protocol 2: three slots, SDR and scRGB.
         std::array<std::uint32_t, 3> {384, 3, 120},  // Protocol 3: three slots, PQ.
         std::array<std::uint32_t, 3> {448, 4, 128},  // Protocol 4: this size, another strength.
         std::array<std::uint32_t, 3> {448, protocol::version + 1, 128},  // A later protocol of this size.
       }) {
    earlier(bytes, protocol_version, metadata_bytes);
    const std::vector<std::uint8_t> before(reinterpret_cast<std::uint8_t *>(state), reinterpret_cast<std::uint8_t *>(state) + bytes);
    bridge = make_receiver();
    for (int i = 0; i < 5; ++i) {
      EXPECT_FALSE(poll()) << protocol_version;
      EXPECT_FALSE(bridge->status(source_rect, packed_width, height)) << protocol_version;
    }
    bridge.reset();
    // No nonce, capability or slot word was written into another release's layout.
    EXPECT_EQ(std::memcmp(before.data(), state, bytes), 0) << protocol_version;
    // Each refusal names both protocols and what to install.
    EXPECT_TRUE(log_checker::line_contains("test_sunshine.log", "ReShade SBS: the Game 3D add-on in process " + std::to_string(GetCurrentProcessId()) + " speaks export protocol " + std::to_string(protocol_version) + " (" + std::to_string(bytes) + "-byte mapping); this host speaks protocol 5 (448 bytes, 4 export slots). Install the add-on of this Sunshine 3D release"))
      << protocol_version;
  }

  // A mapping still being initialised (zero) is retried quietly and attaches once it is published.
  UnmapViewOfFile(state);
  CloseHandle(mapping);
  mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(protocol::shared_state_t), name.c_str());
  ASSERT_NE(mapping, nullptr);
  state = static_cast<protocol::shared_state_t *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(protocol::shared_state_t)));
  ASSERT_NE(state, nullptr);
  bridge = make_receiver();
  EXPECT_FALSE(poll());
  EXPECT_EQ(state->consumer_nonce, 0u);
  *state = protocol::shared_state_t {};
  protocol::metadata_t identity;
  identity.producer_pid = GetCurrentProcessId();
  identity.producer_creation_time = creation_time;
  identity.window = observed.window;
  write_metadata(identity);
  const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
  while (state->consumer_nonce == 0 && bridge_clock_t::now() < deadline) {
    poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_NE(state->consumer_nonce, 0u);
  EXPECT_EQ(state->consumer_protocol, protocol::version);
}

TEST_F(ReShadeBridgeGpu, PublisherIdentityStaysStableAcrossFramesAndTracksResourceReplacement) {
  publish(1);
  const auto first = await_frame();
  ASSERT_TRUE(first);
  EXPECT_EQ(first->producer_process_id, GetCurrentProcessId());
  EXPECT_EQ(first->producer_creation_time, creation_time);
  EXPECT_EQ(first->resource_generation, state->metadata.generation);
  ASSERT_TRUE(await_consumed());

  publish(2);
  ASSERT_TRUE(await_consumed());
  const auto second = poll();
  ASSERT_TRUE(second);
  EXPECT_EQ(second->sequence, 2u);
  EXPECT_EQ(second->producer_process_id, first->producer_process_id);
  EXPECT_EQ(second->producer_creation_time, first->producer_creation_time);
  EXPECT_EQ(second->resource_generation, first->resource_generation);

  ASSERT_TRUE(new_generation());
  publish(1);
  const auto replacement = await_frame();
  ASSERT_TRUE(replacement);
  // Frame sequence can restart at the same value; readiness must track resource identity.
  EXPECT_EQ(replacement->sequence, first->sequence);
  EXPECT_EQ(replacement->producer_process_id, first->producer_process_id);
  EXPECT_EQ(replacement->producer_creation_time, first->producer_creation_time);
  EXPECT_NE(replacement->resource_generation, first->resource_generation);
  EXPECT_EQ(replacement->resource_generation, state->metadata.generation);

  observed.status = platf::foreground_window::status_e::no_foreground;
  EXPECT_FALSE(poll());
}

TEST_F(ReShadeBridgeGpu, ExportsFromAChildWindowOnlyWhileItOwnsTheSource) {
  namespace owner = ::reshade_bridge::window_owner;
  constexpr std::uint64_t child = 0x2468;
  const owner::rect_t source {source_rect.left, source_rect.top, source_rect.right, source_rect.bottom};
  const auto pid = GetCurrentProcessId();
  owner::chain_t chain;
  chain.count = 2;
  chain.complete = chain.visible = true;
  chain.links[0] = {child, pid, source, true, false};
  chain.links[1] = {observed.window, pid, source, true, false};
  const auto exact = chain;
  int queries = 0;
  bridge = std::make_unique<receiver::receiver_t>(consumer.Get(), consumer_context.Get(), [this]() {
    return observed;
  }, [&](std::uint64_t window) {
    ++queries;
    return window == child ? chain : owner::chain_t {};
  });
  // The producer presents to `child`, a child of the foreground root observed.window.
  const auto child_generation = [&]() {
    ASSERT_TRUE(new_generation());
    auto metadata = state->metadata;
    metadata.window = child;
    write_metadata(metadata);
  };
  auto identity = state->metadata;
  identity.window = child;
  identity.generation = identity.accepted_consumer_nonce = identity.ready_fence_handle = 0;
  for (auto &handle : identity.texture_handles) {
    handle = 0;
  }
  state->consumer_nonce = 0;
  write_metadata(identity);
  // Mono observes it as the foreground source.
  ASSERT_TRUE(bridge->status(source_rect, packed_width, height));
  EXPECT_GT(queries, 0);
  EXPECT_FALSE(poll());
  ASSERT_NE(state->consumer_nonce, 0u);
  child_generation();
  publish(1);
  const auto frame = await_frame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->sequence, 1u);

  // Every way the child stops owning the source withdraws the request between two polls.
  struct change_t {
    const char *name;
    std::function<void(owner::chain_t &)> apply;
  };

  for (const auto &change : std::vector<change_t> {
         {"resized", [](owner::chain_t &c) {
            c.links[0].client.right -= 2;
          }},
         {"re-parented to another root", [](owner::chain_t &c) {
            c.links[1].window = 0x999;
          }},
         {"a parent that clips it", [](owner::chain_t &c) {
            c.links[2] = c.links[1];
            c.links[1] = {0x777, c.links[0].process_id, c.links[0].client, true, false};
            c.links[1].client.bottom -= 1;
            c.count = 3;
          }},
         {"overlapped by another covering child", [](owner::chain_t &c) {
            c.links[0].overlapped = true;
          }},
         {"another process", [](owner::chain_t &c) {
            ++c.links[0].process_id;
          }},
         {"hidden", [](owner::chain_t &c) {
            c.visible = false;
          }},
         {"incomplete", [](owner::chain_t &c) {
            c.complete = false;
          }},
       }) {
    SCOPED_TRACE(change.name);
    chain = exact;
    change.apply(chain);
    EXPECT_FALSE(poll());
    EXPECT_EQ(state->consumer_nonce, 0u);
    EXPECT_FALSE(bridge->frame_held());
    EXPECT_FALSE(bridge->status(source_rect, packed_width, height));
    // Owning it again requests a new ring, which exports again.
    chain = exact;
    EXPECT_FALSE(poll());
    ASSERT_NE(state->consumer_nonce, 0u);
    child_generation();
    publish(1);
    ASSERT_TRUE(await_frame());
  }

  // A producer window that is no child of the root at all (another top-level window, or none)
  // is a plain identity mismatch, as before: no frame, and the request stays.
  const auto nonce = state->consumer_nonce;
  auto other = state->metadata;
  other.window = 0x4242;
  write_metadata(other);
  EXPECT_FALSE(poll());
  EXPECT_EQ(state->consumer_nonce, nonce);
}

TEST_F(ReShadeBridgeGpu, RejectsFocusSizeAndProcessIdentityChanges) {
  publish(1);
  ASSERT_TRUE(await_frame());
  // Exercise output admission while this exact producer still owns an acknowledged nonce.
  EXPECT_FALSE(bridge->poll(source_rect, packed_width / 2, height));
  observed.status = platf::foreground_window::status_e::no_foreground;
  EXPECT_FALSE(poll());
  observed.status = platf::foreground_window::status_e::ok;
  observed.client_screen_rect.right -= 1;
  EXPECT_FALSE(poll());
  observed.client_screen_rect.right += 1;
  EXPECT_FALSE(poll());
  ASSERT_TRUE(new_generation());
  auto metadata = state->metadata;
  ++metadata.producer_creation_time;
  write_metadata(metadata);
  publish(1);
  EXPECT_FALSE(poll());
}

TEST_F(ReShadeBridgeGpu, KeepsExactGameEyesAcrossFullscreenDisplayScalingAndGenerationRecovery) {
  constexpr int render_width = 3840;
  constexpr int render_height = 2160;
  constexpr int authored_width = render_width * 2;
  ASSERT_TRUE(new_generation(DXGI_FORMAT_R8G8B8A8_UNORM, protocol::transfer::srgb, render_width, render_height));
  const auto initial_generation = state->metadata.generation;
  RECT capture {100, 200, 100 + 4800, 200 + 2700};
  observed.client_screen_rect = {capture.left, capture.top, capture.right, capture.bottom};
  std::vector<std::uint32_t> authored_pixels(static_cast<std::size_t>(authored_width) * render_height);
  for (int y = 0; y < render_height; ++y) {
    for (int x = 0; x < authored_width; ++x) {
      authored_pixels[static_cast<std::size_t>(y) * authored_width + x] = x < render_width ? 0xFF0000FF : 0xFFFF0000;
    }
  }
  publish_pixels(1, authored_pixels.data(), authored_width * sizeof(std::uint32_t));

  // Eyes that would cover less than half of each stream eye, fitted without distortion, stay
  // unavailable, and the receiver withdraws its request so the producer stops packing stereo.
  EXPECT_FALSE(bridge->poll(capture, authored_width, render_height * 3));
  EXPECT_EQ(state->consumer_nonce, 0u);
  EXPECT_FALSE(bridge->poll(capture, render_width, render_height * 2));
  EXPECT_EQ(state->consumer_nonce, 0u);
  // A fitting request asks again under a fresh nonce, which a new generation answers.
  EXPECT_FALSE(bridge->poll(capture, authored_width, render_height));
  ASSERT_NE(state->consumer_nonce, 0u);
  ASSERT_TRUE(new_generation(DXGI_FORMAT_R8G8B8A8_UNORM, protocol::transfer::srgb, render_width, render_height));
  const auto fitting_generation = state->metadata.generation;
  ASSERT_NE(fitting_generation, initial_generation);
  publish_pixels(1, authored_pixels.data(), authored_width * sizeof(std::uint32_t));

  const auto await_frame_for = [&](int width, int height) {
    const auto deadline = bridge_clock_t::now() + std::chrono::seconds(2);
    do {
      if (auto frame = bridge->poll(capture, width, height)) {
        return frame;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (bridge_clock_t::now() < deadline);
    return std::optional<receiver::frame_t> {};
  };
  const auto await_game_frame = [&]() {
    return await_frame_for(authored_width, render_height);
  };
  const auto expect_native_eyes = [&](ID3D11Texture2D *texture) {
    D3D11_TEXTURE2D_DESC desc {};
    texture->GetDesc(&desc);
    ASSERT_EQ(desc.Width, authored_width);
    ASSERT_EQ(desc.Height, render_height);
    ASSERT_EQ(desc.Format, DXGI_FORMAT_R8G8B8A8_UNORM);
    desc.Width = 4;
    desc.Height = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    ASSERT_EQ(consumer->CreateTexture2D(&desc, nullptr, &staging), S_OK);
    const std::array<UINT, 4> sample_x {0, render_width - 1, render_width, authored_width - 1};
    for (UINT i = 0; i < sample_x.size(); ++i) {
      const D3D11_BOX texel {sample_x[i], render_height / 2, 0, sample_x[i] + 1, render_height / 2 + 1, 1};
      consumer_context->CopySubresourceRegion(staging.Get(), 0, i, 0, 0, texture, 0, &texel);
    }
    D3D11_MAPPED_SUBRESOURCE mapped {};
    ASSERT_EQ(consumer_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), S_OK);
    const std::array<std::uint32_t, 4> expected {0xFF0000FF, 0xFF0000FF, 0xFFFF0000, 0xFFFF0000};
    EXPECT_EQ(std::memcmp(mapped.pData, expected.data(), sizeof(expected)), 0);
    consumer_context->Unmap(staging.Get(), 0);
  };
  const auto scaled_fullscreen = await_game_frame();
  ASSERT_TRUE(scaled_fullscreen);
  expect_native_eyes(scaled_fullscreen->texture);

  // A same-aspect stream of another size receives the native authored eyes; the consumer's
  // linear sampling scales both halves identically. Rounding-sized differences also scale, and a
  // stream of another aspect (16:10, 21:9, 4:3 eyes) receives the same eyes to fit.
  for (const auto &[width, height] : std::array<std::pair<int, int>, 6> {{{4800 * 2, 2700}, {authored_width - 2, render_height}, {authored_width, render_height - 2}, {3840, 1200}, {6880, 1440}, {2880, 1080}}}) {
    const auto scaled = await_frame_for(width, height);
    ASSERT_TRUE(scaled);
    expect_native_eyes(scaled->texture);
  }

  // A different desktop aspect still owns the same exact authored 4K eyes; do not stretch them.
  capture.right = capture.left + 5120;
  capture.bottom = capture.top + 2160;
  observed.client_screen_rect = {capture.left, capture.top, capture.right, capture.bottom};
  const auto wide_fullscreen = await_game_frame();
  ASSERT_TRUE(wide_fullscreen);
  EXPECT_EQ(wide_fullscreen->resource_generation, fitting_generation);
  expect_native_eyes(wide_fullscreen->texture);

  // A matching export does not authorize a partial-desktop or unfocused publisher.
  const auto previous_nonce = state->consumer_nonce;
  --observed.client_screen_rect.right;
  EXPECT_FALSE(bridge->poll(capture, authored_width, render_height));
  // Detaching withdraws the receiver, so the producer cannot build for a stale nonce.
  EXPECT_EQ(state->consumer_nonce, 0u);
  observed.client_screen_rect.right = capture.right;
  EXPECT_FALSE(bridge->poll(capture, authored_width, render_height));
  EXPECT_NE(state->consumer_nonce, 0u);
  EXPECT_NE(state->consumer_nonce, previous_nonce);
  EXPECT_FALSE(bridge->poll(capture, authored_width, render_height));
  ASSERT_TRUE(new_generation(DXGI_FORMAT_R8G8B8A8_UNORM, protocol::transfer::srgb, render_width, render_height));
  publish_pixels(1, authored_pixels.data(), authored_width * sizeof(std::uint32_t));
  const auto recovered = await_game_frame();
  ASSERT_TRUE(recovered);
  EXPECT_NE(recovered->resource_generation, fitting_generation);
  EXPECT_EQ(recovered->producer_process_id, GetCurrentProcessId());
  expect_native_eyes(recovered->texture);
  observed.status = platf::foreground_window::status_e::no_foreground;
  EXPECT_FALSE(bridge->poll(capture, authored_width, render_height));
}

TEST_F(ReShadeBridgeGpu, PreservesScRgbHighlightsAndUsesDeclaredTransferAcrossGenerations) {
  ASSERT_TRUE(new_generation(DXGI_FORMAT_R16G16B16A16_FLOAT, protocol::transfer::scrgb));
  std::array<std::uint64_t, packed_width * height> source_pixels {};
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < packed_width; ++x) {
      // Exact IEEE half components: left (4, 0.5, -0.25, 1), right (12.5, 2, 0, 1).
      // scRGB must preserve both HDR highlights and negative wide-gamut components.
      source_pixels[y * packed_width + x] = x < source_width ? 0x3C00B40038004400ULL : 0x3C00000040004A40ULL;
    }
  }
  const auto row_pitch = packed_width * sizeof(std::uint64_t);
  publish_pixels(1, source_pixels.data(), row_pitch);
  const auto hdr_frame = await_frame();
  ASSERT_TRUE(hdr_frame);
  EXPECT_TRUE(hdr_frame->linear);
  ASSERT_TRUE(await_consumed());
  expect_pixel_bytes(hdr_frame->texture, DXGI_FORMAT_R16G16B16A16_FLOAT, source_pixels.data(), row_pitch);

  // Color declarations cannot be changed underneath an existing resource generation.
  auto metadata = state->metadata;
  metadata.color_transfer = protocol::transfer::srgb;
  write_metadata(metadata);
  EXPECT_FALSE(poll());

  // A float format alone is not proof of HDR. A replacement SDR publisher is admitted
  // without consulting the capture display or the client's HDR output setting.
  ASSERT_TRUE(new_generation(DXGI_FORMAT_R16G16B16A16_FLOAT, protocol::transfer::srgb));
  source_pixels.fill(0x3C00380038003800ULL);  // (0.5, 0.5, 0.5, 1), encoded sRGB.
  publish_pixels(1, source_pixels.data(), row_pitch);
  const auto sdr_frame = await_frame();
  ASSERT_TRUE(sdr_frame);
  EXPECT_FALSE(sdr_frame->linear);
  ASSERT_TRUE(await_consumed());
  expect_pixel_bytes(sdr_frame->texture, DXGI_FORMAT_R16G16B16A16_FLOAT, source_pixels.data(), row_pitch);
}

TEST_F(ReShadeBridgeGpu, ConsumerRestartRequiresNewNonceAndResourceGeneration) {
  publish(1);
  const auto previous = await_frame();
  ASSERT_TRUE(previous);
  const auto previous_nonce = state->consumer_nonce;
  bridge.reset();
  EXPECT_EQ(state->consumer_nonce, 0u);
  bridge = make_receiver();
  EXPECT_FALSE(poll());
  ASSERT_NE(state->consumer_nonce, 0u);
  EXPECT_NE(state->consumer_nonce, previous_nonce);
  EXPECT_NE(state->metadata.accepted_consumer_nonce, state->consumer_nonce);
  ASSERT_TRUE(new_generation());
  publish(1);
  const auto frame = await_frame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->producer_process_id, previous->producer_process_id);
  EXPECT_EQ(frame->producer_creation_time, previous->producer_creation_time);
  EXPECT_NE(frame->resource_generation, previous->resource_generation);
  expect_pixels(frame->texture);

  // Detaching never withdraws the nonce of a replacement receiver.
  constexpr std::uint64_t replacement_nonce = 0x5245504c41434521ULL;
  InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&state->consumer_nonce), static_cast<LONG64>(replacement_nonce));
  bridge.reset();
  EXPECT_EQ(state->consumer_nonce, replacement_nonce);
}

TEST_F(ReShadeBridgeGpu, RequestsAgainWhenItsDeclarationOrItsReplacementIsGone) {
  // Two receivers' requests interleaved: this receiver's consumer_nonce landed last and the other's
  // capability_nonce after this one's, so the producer finds no declaration for this request.
  bridge = make_receiver();
  EXPECT_FALSE(poll());
  const auto overwritten = state->consumer_nonce;
  ASSERT_NE(overwritten, 0u);
  ASSERT_EQ(state->capability_nonce, overwritten);
  constexpr std::uint64_t other_nonce = 0x4f54484552ULL;
  InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&state->capability_nonce), static_cast<LONG64>(other_nonce));
  EXPECT_EQ(protocol::answered_protocol(state->consumer_nonce, state->capability_nonce, state->consumer_protocol), 0u);
  EXPECT_TRUE(bridge->frame_pending());
  // The next poll sends the whole request again, under a new nonce the producer can answer.
  EXPECT_FALSE(poll());
  const auto renewed = state->consumer_nonce;
  ASSERT_NE(renewed, 0u);
  EXPECT_NE(renewed, overwritten);
  EXPECT_EQ(state->capability_nonce, renewed);
  EXPECT_EQ(protocol::answered_protocol(renewed, state->capability_nonce, state->consumer_protocol), protocol::version);
  EXPECT_EQ(protocol::answered_capabilities(renewed, state->capability_nonce, state->consumer_capabilities), protocol::consumer_accepts_pq);
  ASSERT_TRUE(new_generation());
  publish(1);
  ASSERT_TRUE(await_frame());

  // An answered request is never sent again: a declaration written now belongs to another
  // receiver's request in progress, which takes the connection with its consumer_nonce.
  protocol::declare_strength(*state, {other_nonce, 2500});
  bridge->set_depth({3.75f, 0.f});
  InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&state->capability_nonce), static_cast<LONG64>(other_nonce));
  publish(2);
  ASSERT_TRUE(await_frame_after(1));
  EXPECT_EQ(state->consumer_nonce, renewed);
  EXPECT_EQ(state->strength_nonce, other_nonce);
  EXPECT_EQ(state->consumer_strength_milli, 2500u);

  // A replaced receiver stays silent while its replacement owns the connection, and requests
  // again once the connection has no receiver (the replacement detached).
  constexpr std::uint64_t replacement_nonce = 0x5245504c41434521ULL;
  InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&state->capability_nonce), static_cast<LONG64>(replacement_nonce));
  InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&state->consumer_nonce), static_cast<LONG64>(replacement_nonce));
  for (int i = 0; i < 3; ++i) {
    EXPECT_FALSE(poll());
  }
  EXPECT_EQ(state->consumer_nonce, replacement_nonce);
  EXPECT_EQ(state->capability_nonce, replacement_nonce);
  InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&state->consumer_nonce), 0, static_cast<LONG64>(replacement_nonce));
  EXPECT_TRUE(bridge->frame_pending());
  EXPECT_FALSE(poll());
  const auto returned = state->consumer_nonce;
  ASSERT_NE(returned, 0u);
  EXPECT_NE(returned, renewed);
  EXPECT_NE(returned, replacement_nonce);
  EXPECT_EQ(state->capability_nonce, returned);
  EXPECT_FALSE(bridge->frame_held());
  ASSERT_TRUE(new_generation());
  publish(1);
  const auto frame = await_frame();
  ASSERT_TRUE(frame);
  expect_pixels(frame->texture);
}

TEST_F(ReShadeBridgeGpu, RejectsUnacknowledgedNonceAndMetadataBeingReplaced) {
  auto metadata = state->metadata;
  metadata.accepted_consumer_nonce ^= 0x10;
  write_metadata(metadata);
  publish(1);
  EXPECT_FALSE(poll());
  metadata.accepted_consumer_nonce = state->consumer_nonce;
  write_metadata(metadata);
  InterlockedIncrement(reinterpret_cast<volatile LONG *>(&state->metadata_sequence));
  EXPECT_FALSE(poll());
  InterlockedIncrement(reinterpret_cast<volatile LONG *>(&state->metadata_sequence));
  EXPECT_TRUE(await_frame());
}

TEST_F(ReShadeBridgeGpu, ImportsD3D12Rgb10A2BothEyesWithoutWaitingForProducerFence) {
  // Load the test-only producer API without adding a D3D12 dependency to the host.
  struct module_t {
    HMODULE handle = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);

    ~module_t() {
      if (handle) {
        FreeLibrary(handle);
      }
    }
  } module;

  if (!module.handle) {
    GTEST_SKIP() << "D3D12 runtime is unavailable";
  }
  const auto create_device = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(GetProcAddress(module.handle, "D3D12CreateDevice"));
  ASSERT_NE(create_device, nullptr);
  ComPtr<IDXGIDevice> dxgi_device;
  ComPtr<IDXGIAdapter> adapter;
  ASSERT_EQ(producer.As(&dxgi_device), S_OK);
  ASSERT_EQ(dxgi_device->GetAdapter(&adapter), S_OK);
  ComPtr<ID3D12Device> device12;
  const auto created = create_device(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device12));
  if (FAILED(created)) {
    GTEST_SKIP() << "D3D12 is unavailable on the capture adapter: " << std::hex << created;
  }

  D3D12_COMMAND_QUEUE_DESC queue_desc {};
  queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  ASSERT_EQ(device12->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), S_OK);
  ASSERT_EQ(device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), S_OK);
  ASSERT_EQ(device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&commands)), S_OK);

  shared_ring_t shared_handles;
  std::array<ComPtr<ID3D12Resource>, protocol::slot_count> textures;
  ComPtr<ID3D12Fence> ready_fence;
  ASSERT_EQ(device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready_fence)), S_OK);
  ASSERT_EQ(device12->CreateSharedHandle(ready_fence.Get(), nullptr, GENERIC_ALL, nullptr, &shared_handles.fence_handle), S_OK);
  D3D12_HEAP_PROPERTIES heap {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = packed_width;
  desc.Height = height;
  desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
  desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
  auto metadata = state->metadata;
  ++metadata.generation;
  metadata.dxgi_format = desc.Format;
  metadata.ready_fence_handle = reinterpret_cast<std::uintptr_t>(shared_handles.fence_handle);
  for (std::uint32_t i = 0; i < protocol::slot_count; ++i) {
    ASSERT_EQ(device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&textures[i])), S_OK);
    ASSERT_EQ(device12->CreateSharedHandle(textures[i].Get(), nullptr, GENERIC_ALL, nullptr, &shared_handles.handles[i]), S_OK);
    metadata.texture_handles[i] = reinterpret_cast<std::uintptr_t>(shared_handles.handles[i]);
    state->slots[i] = protocol::slot_t {};
    state->slots[i].control = protocol::slot_control(metadata.generation, protocol::slot_state::free);
  }
  write_metadata(metadata);

  D3D12_DESCRIPTOR_HEAP_DESC rtv_desc {};
  rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  rtv_desc.NumDescriptors = 1;
  ComPtr<ID3D12DescriptorHeap> rtvs;
  ASSERT_EQ(device12->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtvs)), S_OK);
  const auto target = rtvs->GetCPUDescriptorHandleForHeapStart();
  device12->CreateRenderTargetView(textures[0].Get(), nullptr, target);
  D3D12_RESOURCE_BARRIER transition {};
  transition.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  transition.Transition.pResource = textures[0].Get();
  transition.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  transition.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
  transition.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
  commands->ResourceBarrier(1, &transition);
  const float red[4] {1.0f, 0.0f, 0.0f, 1.0f};
  const float blue[4] {0.0f, 0.0f, 1.0f, 1.0f};
  const D3D12_RECT left {0, 0, source_width, height}, right {source_width, 0, packed_width, height};
  commands->ClearRenderTargetView(target, red, 1, &left);
  commands->ClearRenderTargetView(target, blue, 1, &right);
  std::swap(transition.Transition.StateBefore, transition.Transition.StateAfter);
  commands->ResourceBarrier(1, &transition);
  ASSERT_EQ(commands->Close(), S_OK);
  ID3D12CommandList *submission = commands.Get();
  queue->ExecuteCommandLists(1, &submission);

  auto &slot = state->slots[0];
  slot.sequence = 1;
  LARGE_INTEGER qpc {};
  ASSERT_TRUE(QueryPerformanceCounter(&qpc));
  slot.qpc = qpc.QuadPart;
  MemoryBarrier();
  InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&slot.control), static_cast<LONG64>(protocol::slot_control(metadata.generation, protocol::slot_state::ready)));
  const auto started = bridge_clock_t::now();
  for (int i = 0; i < 20; ++i) {
    EXPECT_FALSE(poll());
  }
  EXPECT_LT(bridge_clock_t::now() - started, std::chrono::milliseconds(500));
  EXPECT_EQ(protocol::control_state(slot.control), protocol::slot_state::ready);
  ASSERT_EQ(queue->Signal(ready_fence.Get(), 1), S_OK);
  const auto frame = await_frame();
  ASSERT_TRUE(frame);
  EXPECT_EQ(frame->sequence, 1u);
  EXPECT_FALSE(frame->linear);
  EXPECT_EQ(protocol::control_state(slot.control), protocol::slot_state::reading);
  expect_pixels(frame->texture, DXGI_FORMAT_R10G10B10A2_UNORM, 0xC00003FF, 0xFFF00000);
}
