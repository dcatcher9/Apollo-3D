/**
 * @file tests/unit/test_stream_pings.cpp
 * @brief Initial A/V peer selection across startup, cancellation and reconnect.
 */
#include "src/stream_pings.h"

#include <atomic>
#include <future>
#include <gtest/gtest.h>

namespace {
  using namespace std::literals;
  using lane = stream::detail::media_lane_e;
  using pings_t = stream::detail::initial_pings_t<unsigned>;

  TEST(StreamPings, PreservesEarlyPeersIndependentlyUntilStopped) {
    pings_t pings {"launch"};
    ASSERT_TRUE(pings.accept(lane::audio, "launch", 123u));
    EXPECT_FALSE(pings.wait(lane::video, 0ms));
    ASSERT_TRUE(pings.accept(lane::video, "launch", 456u));
    EXPECT_FALSE(pings.accept(lane::audio, "launch", 789u));
    EXPECT_EQ(pings.wait(lane::audio, 0ms), 123u);
    EXPECT_EQ(pings.wait(lane::video, 0ms), 456u);
    EXPECT_FALSE(pings.accept(lane::video, "launch", 789u));
    EXPECT_EQ(pings.wait(lane::video, 0ms), 456u);
    pings.stop();
    EXPECT_FALSE(pings.wait(lane::audio, 0ms));
  }

  TEST(StreamPings, RequiresExactNonemptyBinaryIdentity) {
    pings_t pings {"abc\0def"sv};
    EXPECT_FALSE(pings.accept(lane::audio, "abc", 1u));
    EXPECT_FALSE(pings.accept(lane::audio, "abc\0xyz"sv, 2u));
    EXPECT_TRUE(pings.accept(lane::audio, "abc\0def"sv, 3u));
    EXPECT_EQ(pings.wait(lane::audio, 0ms), 3u);
    EXPECT_FALSE(pings_t {""}.accept(lane::audio, "", 4u));
  }

  TEST(StreamPings, StopReleasesBothWaitsAndRejectsLateArrivals) {
    pings_t pings {"launch"};
    auto wait = [&](lane channel) { return pings.wait(channel, 5s); };
    auto video = std::async(std::launch::async, wait, lane::video);
    auto audio = std::async(std::launch::async, wait, lane::audio);
    pings.stop();
    EXPECT_EQ(video.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(audio.wait_for(1s), std::future_status::ready);
    EXPECT_FALSE(video.get());
    EXPECT_FALSE(audio.get());
    EXPECT_FALSE(pings.accept(lane::video, "launch", 123u));
  }

  TEST(StreamPings, InFlightCallbackCannotRedirectSuccessor) {
    std::atomic<std::weak_ptr<pings_t>> route;
    auto previous = std::make_shared<pings_t>("first");
    route.store(previous);
    auto callback = route.load().lock();
    previous.reset();
    auto next = std::make_shared<pings_t>("next");
    route.store(next);
    ASSERT_TRUE(callback);
    EXPECT_TRUE(callback->accept(lane::video, "first", 123u));
    callback->stop();
    EXPECT_FALSE(next->wait(lane::video, 0ms));
    EXPECT_FALSE(next->accept(lane::video, "first", 123u));
    EXPECT_TRUE(next->accept(lane::video, "next", 456u));
    next.reset();
    EXPECT_TRUE(route.load().expired());
  }
}  // namespace
