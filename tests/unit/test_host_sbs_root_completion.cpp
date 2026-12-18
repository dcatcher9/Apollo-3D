/**
 * @file tests/unit/test_host_sbs_root_completion.cpp
 * @brief CPU tests of the joined root's completion event, its readiness queries and its release.
 */
#include "../tests_common.h"
#include "host_sbs_fake_cuda_events.h"

#include <src/host_sbs/root_completion.h>

#include <cstdint>

namespace {
  using host_sbs_fake_cuda::fake_event_api;
  using host_sbs_fake_cuda::fake_events;
  using models::host_sbs_root_completion::creation_e;
  using models::host_sbs_root_completion::readiness_e;
  using models::host_sbs_root_completion::root_completion_t;

  // Driver results the trimmed CUresult declaration does not name.
  constexpr auto launch_failed = static_cast<CUresult>(719);
  constexpr auto not_attempted = static_cast<CUresult>(-1);

  const auto stream = reinterpret_cast<CUstream>(static_cast<std::uintptr_t>(0x2000));
}  // namespace

TEST(HostSbsRootCompletionTest, WithoutTheEventApiCompletionIsLeftToTheStreamQuery) {
  fake_events = {};
  auto api = fake_event_api();
  api.cuEventQuery = nullptr;
  root_completion_t root;

  const auto creation = root.create_event(api);
  EXPECT_EQ(creation.outcome, creation_e::api_incomplete);
  EXPECT_FALSE(root.poll_available());
  EXPECT_EQ(fake_events.calls, "") << "an incomplete event API must not create an event";

  const auto event = root.query_event(api);
  EXPECT_FALSE(event.attempted);
  EXPECT_EQ(event.readiness, readiness_e::failed);

  fake_events.stream_query_result = CUDA_ERROR_NOT_READY;
  const auto busy = root_completion_t::query_stream(api, stream);
  EXPECT_TRUE(busy.attempted);
  EXPECT_EQ(busy.readiness, readiness_e::busy);
  fake_events.stream_query_result = CUDA_SUCCESS;
  EXPECT_EQ(root_completion_t::query_stream(api, stream).readiness, readiness_e::ready);
  fake_events.stream_query_result = launch_failed;
  const auto failed = root_completion_t::query_stream(api, stream);
  EXPECT_TRUE(failed.attempted);
  EXPECT_EQ(failed.result, launch_failed);
  EXPECT_EQ(failed.readiness, readiness_e::failed);
  EXPECT_EQ(fake_events.calls, "SSS");

  // Neither a missing stream nor a missing export reaches the driver.
  EXPECT_FALSE(root_completion_t::query_stream(api, nullptr).attempted);
  api.cuStreamQuery = nullptr;
  const auto unavailable = root_completion_t::query_stream(api, stream);
  EXPECT_FALSE(unavailable.attempted);
  EXPECT_EQ(unavailable.readiness, readiness_e::failed);
  EXPECT_EQ(fake_events.calls, "SSS");
}

TEST(HostSbsRootCompletionTest, AFailedCreationLeavesPollingOff) {
  fake_events = {};
  auto api = fake_event_api();
  {
    fake_events.create_result = launch_failed;
    root_completion_t root;
    const auto creation = root.create_event(api);
    EXPECT_EQ(creation.outcome, creation_e::failed);
    EXPECT_EQ(creation.result, launch_failed);
    EXPECT_FALSE(root.poll_available());
    // The owner's release after the failure finds no event to destroy.
    EXPECT_EQ(root.release_event(api), CUDA_SUCCESS);
    EXPECT_EQ(fake_events.calls, "C");
  }
  {
    fake_events = {};
    fake_events.create_returns_no_event = true;
    root_completion_t root;
    const auto creation = root.create_event(api);
    EXPECT_EQ(creation.outcome, creation_e::failed);
    EXPECT_EQ(creation.result, CUDA_SUCCESS);
    EXPECT_FALSE(root.poll_available());
  }
}

TEST(HostSbsRootCompletionTest, AnswersBusyReadyAndFailedOnlyForARecordedRoot) {
  fake_events = {};
  auto api = fake_event_api();
  root_completion_t root;
  ASSERT_EQ(root.create_event(api).outcome, creation_e::created);
  EXPECT_TRUE(root.poll_available());
  EXPECT_FALSE(root.pending_recorded());
  EXPECT_FALSE(root.ever_recorded());

  // No root recorded the event yet, so there is nothing to answer for.
  EXPECT_FALSE(root.query_event(api).attempted);
  EXPECT_EQ(fake_events.event_queries, 0);

  EXPECT_EQ(root.record(api, stream), CUDA_SUCCESS);
  EXPECT_TRUE(root.pending_recorded());
  EXPECT_TRUE(root.ever_recorded());

  fake_events.query_result = CUDA_ERROR_NOT_READY;
  const auto busy = root.query_event(api);
  EXPECT_TRUE(busy.attempted);
  EXPECT_EQ(busy.result, CUDA_ERROR_NOT_READY);
  EXPECT_EQ(busy.readiness, readiness_e::busy);

  fake_events.query_result = CUDA_SUCCESS;
  EXPECT_EQ(root.query_event(api).readiness, readiness_e::ready);

  fake_events.query_result = launch_failed;
  const auto failed = root.query_event(api);
  EXPECT_TRUE(failed.attempted);
  EXPECT_EQ(failed.result, launch_failed);
  EXPECT_EQ(failed.readiness, readiness_e::failed);
  // A failed query changes no state: the owner decides what it means.
  EXPECT_TRUE(root.pending_recorded());
  EXPECT_TRUE(root.poll_available());

  root.clear_pending();
  EXPECT_FALSE(root.pending_recorded());
  EXPECT_TRUE(root.ever_recorded());
  EXPECT_FALSE(root.query_event(api).attempted);
  EXPECT_EQ(fake_events.calls, "CRQQQ");
}

TEST(HostSbsRootCompletionTest, AFailedRecordLeavesNoEventToPollAndLatchesNothing) {
  fake_events = {};
  auto api = fake_event_api();
  root_completion_t root;
  ASSERT_EQ(root.create_event(api).outcome, creation_e::created);
  ASSERT_EQ(root.record(api, stream), CUDA_SUCCESS);

  fake_events.record_result = launch_failed;
  EXPECT_EQ(root.record(api, stream), launch_failed);
  EXPECT_FALSE(root.pending_recorded()) << "the earlier record must not answer for this root";
  EXPECT_FALSE(root.query_event(api).attempted);
  EXPECT_EQ(fake_events.event_queries, 0);

  // Without a stream nothing reaches the driver.
  fake_events.record_result = CUDA_SUCCESS;
  EXPECT_EQ(root.record(api, nullptr), not_attempted);
  EXPECT_FALSE(root.pending_recorded());
  EXPECT_EQ(fake_events.records, 2);

  // The collaborator keeps no failure: its owner latches one, or records again.
  EXPECT_TRUE(root.poll_available());
  EXPECT_EQ(root.record(api, stream), CUDA_SUCCESS);
  EXPECT_TRUE(root.pending_recorded());
  EXPECT_EQ(root.query_event(api).readiness, readiness_e::ready);
}

TEST(HostSbsRootCompletionTest, ReleaseDestroysTheEventOnceAndOnlyIfOneExists) {
  fake_events = {};
  auto api = fake_event_api();
  {
    // Nothing was created: neither release step reaches the driver. cuStreamDestroy is not
    // even exported by this table.
    root_completion_t untouched;
    EXPECT_TRUE(untouched.release_notification_stream(api));
    EXPECT_EQ(untouched.release_event(api), CUDA_SUCCESS);
    EXPECT_EQ(fake_events.calls, "");
  }

  root_completion_t root;
  ASSERT_EQ(root.create_event(api).outcome, creation_e::created);
  ASSERT_EQ(root.record(api, stream), CUDA_SUCCESS);

  // A failed destroy keeps the handle and still ends polling for the pending root.
  fake_events.destroy_result = launch_failed;
  EXPECT_EQ(root.release_event(api), launch_failed);
  EXPECT_FALSE(root.poll_available());
  EXPECT_FALSE(root.pending_recorded());
  EXPECT_TRUE(root.ever_recorded());
  EXPECT_EQ(fake_events.destroyed, 1);

  fake_events.destroy_result = CUDA_SUCCESS;
  EXPECT_TRUE(root.release_notification_stream(api));
  EXPECT_EQ(root.release_event(api), CUDA_SUCCESS);
  EXPECT_EQ(fake_events.destroyed, 2);
  EXPECT_EQ(root.release_event(api), CUDA_SUCCESS);
  EXPECT_EQ(fake_events.destroyed, 2) << "a released event must not be destroyed again";
  EXPECT_EQ(fake_events.calls, "CRDD");
}

TEST(HostSbsRootCompletionTest, DestructionMakesNoCudaCall) {
  fake_events = {};
  auto api = fake_event_api();
  {
    root_completion_t root;
    ASSERT_EQ(root.create_event(api).outcome, creation_e::created);
    ASSERT_EQ(root.record(api, stream), CUDA_SUCCESS);
    // An owner that cannot prove the stream idle abandons the handles.
  }
  EXPECT_EQ(fake_events.calls, "CR");

  // A driver that lost its destroy export cannot release an existing event.
  root_completion_t root;
  ASSERT_EQ(root.create_event(api).outcome, creation_e::created);
  api.cuEventDestroy = nullptr;
  EXPECT_EQ(root.release_event(api), not_attempted);
  EXPECT_EQ(fake_events.destroyed, 0);
}
