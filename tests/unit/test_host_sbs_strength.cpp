/**
 * @file tests/unit/test_host_sbs_strength.cpp
 * @brief The client's Host 3D strength request (0x300E) and the range its owners keep to.
 */
#include <bit>
#include <cstdint>
#include <limits>
#include <string>
#include <winsock2.h>

// Keep Boost.Asio/Winsock2 ahead of the Windows headers stream.h brings in.
// clang-format off
#include <src/depth_coordinate_v2.h>
#include <src/stream.h>
// clang-format on

#include <gtest/gtest.h>

namespace {
  std::string strength_request(const float strength, const std::uint8_t version = 1, const std::uint8_t source = 0) {
    std::string body(stream::HOST_SBS_STRENGTH_PAYLOAD_SIZE, '\0');
    body[0] = static_cast<char>(version);
    body[1] = static_cast<char>(source);
    const auto bits = std::bit_cast<std::uint32_t>(strength);
    for (unsigned i = 0; i < 4; ++i) {
      body[4 + i] = static_cast<char>((bits >> (i * 8)) & 0xFF);
    }
    return body;
  }
}  // namespace

TEST(FocusRequest, StatusRequiresMatchingRouteGenerationAndDraw) {
  config::focus_control_t state;
  state.publish(42, 1, config::focus_control_t::off);
  state.requested.store(1);
  EXPECT_EQ(state.status(42, 1), config::focus_control_t::pending);
  state.publish(42, 1, config::focus_control_t::applied);
  EXPECT_EQ(state.status(42, 1), config::focus_control_t::applied);
  EXPECT_EQ(state.status(43, 1), config::focus_control_t::unavailable);
  EXPECT_EQ(state.status(42, 3), config::focus_control_t::unavailable);
  state.publish(42, 3, config::focus_control_t::unavailable);
  EXPECT_EQ(state.status(42, 3), config::focus_control_t::unavailable);
  const auto query = stream::decode_focus_v2(std::string {2, 2, 3, 1});
  ASSERT_TRUE(query);
  EXPECT_EQ(query->sequence, 259);
  EXPECT_FALSE(stream::decode_focus_v2(std::string {2, 3, 1, 0}));
  EXPECT_FALSE(stream::decode_focus_v2(std::string {2, 1, 0, 0}));
}

TEST(FocusRequest, OnlyAcceptsV1ModesAndZeroReservedBytes) {
  for (unsigned i = 0; i < 256; ++i) {
    const std::string body {1, static_cast<char>(i), 0, 0};
    const auto decoded = stream::decode_focus_payload(body);
    ASSERT_EQ(decoded.has_value(), i < 2);
    if (decoded) {
      EXPECT_EQ(*decoded, i);
    }
  }
  EXPECT_FALSE(stream::decode_focus_payload(""));
  EXPECT_FALSE(stream::decode_focus_payload(std::string(5, 0)));
  EXPECT_FALSE(stream::decode_focus_payload(std::string {2, 1, 0, 0}));
  EXPECT_FALSE(stream::decode_focus_payload(std::string {1, 1, 1, 0}));
  EXPECT_FALSE(stream::decode_focus_payload(std::string {1, 1, 0, 1}));
}

TEST(HostSbsStrengthRequest, TakesEveryValueInRangeIncludingBothEnds) {
  for (const float strength : {1.5f, 1.55f, 1.75f, 2.0f, 2.5f, 3.0f, 3.45f, 3.5f}) {
    const auto decoded = stream::decode_host_sbs_strength_payload(strength_request(strength));
    ASSERT_TRUE(decoded.has_value()) << strength;
    EXPECT_EQ(decoded->strength, strength);
    EXPECT_EQ(decoded->source, stream::strength_source_e::host);
  }
}

TEST(HostSbsStrengthRequest, NamesTheConversionItIsFor) {
  const auto game = stream::decode_host_sbs_strength_payload(strength_request(2.25f, 1, 1));
  ASSERT_TRUE(game.has_value());
  EXPECT_EQ(game->source, stream::strength_source_e::game);
  EXPECT_EQ(game->strength, 2.25f);
  for (const std::uint8_t unknown : {std::uint8_t {2}, std::uint8_t {3}, std::uint8_t {255}}) {
    EXPECT_FALSE(stream::decode_host_sbs_strength_payload(strength_request(1.75f, 1, unknown)).has_value()) << int {unknown};
  }
}

TEST(HostSbsStrengthRequest, RefusesAValueOutsideTheRangeOrNotANumber) {
  for (const float strength : {1.49f, 3.51f, 0.0f, -1.75f, 100.0f, std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
    EXPECT_FALSE(stream::decode_host_sbs_strength_payload(strength_request(strength)).has_value()) << strength;
  }
}

TEST(HostSbsStrengthRequest, PadCarriesSignedHundredthsWithStrength) {
  for (int step = -128; step <= 127; ++step) {
    auto body = strength_request(3.2f, 2, 1);
    body[2] = static_cast<char>(step);
    const auto result = stream::decode_host_sbs_strength_payload(body);
    ASSERT_EQ(result.has_value(), step >= -20 && step <= 80);
    if (result) {
      EXPECT_EQ(result->strength, 3.2f);
      EXPECT_EQ(result->zero_adjustment, step / 100.f);
    }
    body[3] = 1;
    EXPECT_FALSE(stream::decode_host_sbs_strength_payload(body));
  }
}

TEST(HostSbsStrengthRequest, IndependentVolumeAcrossBothSources) {
  for (int source : {0, 1}) {
    auto body = strength_request(1.5f, 3, source);
    body[2] = -20;
    for (int percent = 0; percent <= 255; ++percent) {
      body[3] = static_cast<char>(percent);
      const auto result = stream::decode_host_sbs_strength_payload(body);
      ASSERT_EQ(result.has_value(), percent <= 70);
      if (result) {
        EXPECT_EQ(result->volume_percent, percent * 5);
        EXPECT_EQ(result->zero_adjustment, -0.2f);
      }
    }
  }
  models::depth_coordinate_v2::live_pop_t controls(2.f, .25f, 100);
  const auto gain = controls.gain();
  controls.request(2.f, .25f, 0);
  EXPECT_TRUE(controls.admit_root());
  EXPECT_EQ(controls.volume_control(true), 1u);
  EXPECT_EQ(controls.volume_weight(), 0.f);
  controls.request(2.f, .25f, 350);
  EXPECT_TRUE(controls.admit_root());
  EXPECT_EQ(controls.gain(), gain);
  EXPECT_EQ(controls.volume_control(true), 351u);
  EXPECT_EQ(controls.volume_control(false), 0u);
  controls.request(3.f, 0.f, 351);
  EXPECT_FALSE(controls.admit_root());
}

TEST(HostSbsStrengthRequest, RefusesABodyOfAnotherShape) {
  EXPECT_FALSE(stream::decode_host_sbs_strength_payload(strength_request(1.75f, 0)).has_value());
  EXPECT_FALSE(stream::decode_host_sbs_strength_payload(strength_request(1.75f, 4)).has_value());
  for (const std::size_t reserved : {2u, 3u}) {
    auto body = strength_request(1.75f);
    body[reserved] = 1;
    EXPECT_FALSE(stream::decode_host_sbs_strength_payload(body).has_value()) << reserved;
  }
  for (const std::size_t size : {0u, 4u, 7u, 9u, 16u}) {
    auto body = strength_request(1.75f);
    body.resize(size, '\0');
    EXPECT_FALSE(stream::decode_host_sbs_strength_payload(body).has_value()) << size;
  }
}

TEST(HostSbsStrengthRange, LiveRangeAndDefaultAreIndependentOfOfflineConversion) {
  EXPECT_EQ(config::host_sbs_pop_strength::initial, 2.0);
  EXPECT_TRUE(config::host_sbs_pop_strength::valid(1.5));
  EXPECT_TRUE(config::host_sbs_pop_strength::valid(3.5));
  EXPECT_FALSE(config::host_sbs_pop_strength::valid(1.499));
  EXPECT_FALSE(config::host_sbs_pop_strength::valid(3.501));
  EXPECT_FALSE(config::host_sbs_pop_strength::valid(std::numeric_limits<double>::quiet_NaN()));
  EXPECT_EQ(config::video_t {}.local_ar_pop_strength, 2.0);
  EXPECT_EQ(config::video_t {}.local_monitor_pop_strength, 2.0);
  EXPECT_EQ(config::video_t {}.sbs.pop_strength, 1.75);
  EXPECT_FALSE(config::video_t {}.sbs.volume);
}

TEST(HostSbsStrengthRange, VolumeFollowsOnlyTheAdmittedHorizontalPosition) {
  models::depth_coordinate_v2::live_pop_t pop {2.f};
  const auto weight = [&]() { return std::bit_cast<float>(pop.volume_weight_bits(true)); };
  EXPECT_FLOAT_EQ(weight(), 1.f);
  pop.request(1.5f, 0.8f);
  EXPECT_FLOAT_EQ(weight(), 1.f);
  ASSERT_TRUE(pop.admit_root());
  EXPECT_FLOAT_EQ(weight(), 0.f);
  pop.request(1.75f, 0.8f);
  ASSERT_TRUE(pop.admit_root());
  EXPECT_FLOAT_EQ(weight(), 0.5f);
  pop.request(1.75f, -0.2f);
  ASSERT_TRUE(pop.admit_root());
  EXPECT_FLOAT_EQ(weight(), 0.5f);
  for (int tick = 36; tick <= 70; ++tick) {
    const float previous = weight();
    pop.request(tick / 20.f);
    ASSERT_TRUE(pop.admit_root());
    EXPECT_GT(weight(), previous);
    EXPECT_EQ(pop.volume_weight_bits(false), 0u);
  }
  EXPECT_FLOAT_EQ(weight(), 2.0f);
  using models::depth_coordinate_v2::volume_weight_for_pop;
  EXPECT_FLOAT_EQ(volume_weight_for_pop(2.25f), 1.15f);
  EXPECT_FLOAT_EQ(volume_weight_for_pop(2.5f), 1.30f);
  EXPECT_FLOAT_EQ(volume_weight_for_pop(3.0f), 1.65f);
  EXPECT_FLOAT_EQ(volume_weight_for_pop(3.3f), 1.86f);
  EXPECT_FLOAT_EQ(volume_weight_for_pop(4.0f), 2.0f);
}

TEST(HostSbsStrengthRange, LocalAdjustmentSharesTheStreamRange) {
  EXPECT_EQ(config::host_sbs_zero_adjustment::initial, 0.0);
  EXPECT_TRUE(config::host_sbs_zero_adjustment::valid(-0.20));
  EXPECT_TRUE(config::host_sbs_zero_adjustment::valid(0.80));
  EXPECT_FALSE(config::host_sbs_zero_adjustment::valid(-0.21));
  EXPECT_FALSE(config::host_sbs_zero_adjustment::valid(0.81));
  EXPECT_FALSE(config::host_sbs_zero_adjustment::valid(std::numeric_limits<double>::quiet_NaN()));
  EXPECT_EQ(config::video_t {}.local_ar_zero_adjustment, 0.0);
  EXPECT_EQ(config::video_t {}.local_monitor_zero_adjustment, 0.0);
  // Every value the range admits is one the estimator takes, and its ends are the wire's.
  for (const float adjustment : {-0.20f, 0.0f, 0.80f}) {
    models::depth_coordinate_v2::live_pop_t pop {2.0f};
    pop.request(2.0f, adjustment);
    EXPECT_EQ(pop.admit_root(), adjustment != 0.0f) << adjustment;
    EXPECT_FLOAT_EQ(pop.adjustment(), adjustment);
  }
}
