/** Actual eager preparation-owner orchestration, with only the two GPU operations replaced. */
#include <gtest/gtest.h>

#include "src/config.h"
#include "src/live_model_preparation.h"
#include "src/live_model_preparation_test.h"
#include "src/tensorrt_engine_pool.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
  using namespace std::chrono_literals;
  using access_t = models::testing::live_model_preparation_test_access;
  using hooks_t = models::testing::preparation_hooks_t;
  using stage_t = models::testing::preparation_stage_e;

  struct operation_gate_t {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false;
    bool released = false;
    bool timed_out = false;

    void hold() {
      std::unique_lock lock(mutex);
      entered = true;
      changed.notify_all();
      timed_out = !changed.wait_for(lock, 10s, [&] {
        return released;
      });
    }

    bool wait_entered() {
      std::unique_lock lock(mutex);
      return changed.wait_for(lock, 3s, [&] {
        return entered;
      });
    }

    void release() {
      std::lock_guard lock(mutex);
      released = true;
      changed.notify_all();
    }
  };

  struct release_gate_t {
    operation_gate_t &gate;

    ~release_gate_t() {
      gate.release();
    }
  };

  struct joined_operation_t {
    operation_gate_t &gate;
    std::thread thread;

    ~joined_operation_t() {
      gate.release();
      if (thread.joinable()) {
        thread.join();
      }
    }
  };

  config::depth_model_info model() {
    return {"owned-test-model-" + std::string(96, 'm'), "https://invalid.example/" + std::string(96, 'u')};
  }

  constexpr auto expected_stages = std::to_array<stage_t>({
    stage_t::worker_enter,
    stage_t::depth_finished,
    stage_t::text_mask_finished,
    stage_t::worker_exit,
  });
}  // namespace

TEST(LiveModelPreparationTest, ColdTextBuildLetsDepthHitAndCheckoutProceedButExcludesAnotherBuilder) {
  namespace pool = models::tensorrt_engine_pool;
  using kind = pool::plan_kind_e;
  pool::engine_plan_cache_t cache;
  // Use existing regular files only for the real disk-hit check. A repair
  // forces the production cold path with the GPU callback replaced by a gate.
  pool::engine_artifact text, depth;
  text.engine_path = std::filesystem::path(SUNSHINE_SOURCE_DIR) / "src/tensorrt_engine_pool.h";
  depth.engine_path = std::filesystem::path(SUNSHINE_SOURCE_DIR) / "src/tensorrt_engine_pool.cpp";
  auto duplicate = text;
  auto depth_repair = depth;
  operation_gate_t gate;
  std::atomic<unsigned> text_builds {0}, depth_builds {0};
  auto building = std::async(std::launch::async, [&] {
    return cache.ensure(kind::text_mask, text, text.engine_path, true, [&] {
      ++text_builds;
      gate.hold();
      return true;
    });
  });
  release_gate_t release {gate};
  ASSERT_TRUE(gate.wait_entered());
  auto hit = std::async(std::launch::async, [&] {
    if (!cache.ensure(kind::depth, depth, {}, false, [&] {
          ++depth_builds;
          return false;
        })) {
      return false;
    }
    auto owner = pool::lock_engine_initialization("test:depth-during-text");
    std::lock_guard lock(pool::g_trt_mutex);
    pool::engine_slot slot;
    return pool::reserve_startup_context_locked(slot) == pool::startup_context_reservation_e::create;
  });
  EXPECT_EQ(hit.wait_for(3s), std::future_status::ready);
  EXPECT_EQ(depth_builds.load(), 0u);

  std::promise<void> depth_started, duplicate_started;
  auto repairing = std::async(std::launch::async, [&] {
    depth_started.set_value();
    return cache.ensure(kind::depth, depth_repair, depth_repair.engine_path, true, [&] {
      ++depth_builds;
      return true;
    });
  });
  auto waiting = std::async(std::launch::async, [&] {
    duplicate_started.set_value();
    return cache.ensure(kind::text_mask, duplicate, duplicate.engine_path, true, [&] {
      ++text_builds;
      return false;
    });
  });
  depth_started.get_future().wait();
  duplicate_started.get_future().wait();
  EXPECT_EQ(repairing.wait_for(20ms), std::future_status::timeout);
  EXPECT_EQ(waiting.wait_for(20ms), std::future_status::timeout);
  EXPECT_EQ(depth_builds.load(), 0u);
  gate.release();
  EXPECT_TRUE(building.get());
  EXPECT_TRUE(hit.get());
  EXPECT_TRUE(repairing.get());
  EXPECT_TRUE(waiting.get());
  EXPECT_FALSE(gate.timed_out);
  EXPECT_EQ(text_builds.load(), 1u);
  EXPECT_EQ(depth_builds.load(), 1u);
  EXPECT_EQ(text.generation, 1u);
  EXPECT_EQ(duplicate.generation, text.generation);
  EXPECT_EQ(depth.generation, 0u);
  EXPECT_EQ(depth_repair.generation, 1u);
}

TEST(LiveModelPreparationTest, StartupJoinsColdTextBuilderEvenWhenLiveContextRemainsCheckedOut) {
  namespace pool = models::tensorrt_engine_pool;
  using reservation = pool::startup_context_reservation_e;
  pool::engine_slot slot;
  constexpr auto key = "test:text-mask-live-first";
  auto live = pool::lock_engine_initialization(key);
  ASSERT_TRUE(slot.context_accounting.reserve(pool::slot_context_limit(slot)));
  std::promise<void> started;
  auto startup = std::async(std::launch::async, [&] {
    started.set_value();
    auto owner = pool::lock_engine_initialization(key);
    std::lock_guard lock(pool::g_trt_mutex);
    return pool::reserve_startup_context_locked(slot);
  });
  started.get_future().wait();
  EXPECT_EQ(startup.wait_for(20ms), std::future_status::timeout);
  {
    auto other_adapter = pool::lock_engine_initialization("test:other:text-mask");
    std::lock_guard lock(pool::g_trt_mutex);
    slot.context_accounting.mark_warmed();
  }
  live.unlock();
  EXPECT_EQ(startup.get(), reservation::resident_warmed);
  EXPECT_EQ(slot.context_accounting.allocated(), 1u);
  EXPECT_TRUE(slot.context_pool.empty());
  // A second actual stream can still get its own context. Failure of the first
  // warmup must also permit a fresh reservation within the physical cap.
  std::lock_guard lock(pool::g_trt_mutex);
  EXPECT_TRUE(slot.context_accounting.reserve(pool::slot_context_limit(slot)));
  slot.context_accounting.release_reservation();
  slot.context_accounting.quarantine(true);
  EXPECT_EQ(pool::reserve_startup_context_locked(slot), reservation::create);
  EXPECT_EQ(slot.context_accounting.quarantined(), 1u);
}

TEST(LiveModelPreparationTest, StartedWorkerOwnsItsArgumentsAndRunsTheOriginalOperationOrder) {
  operation_gate_t gate;
  std::mutex mutex;
  std::vector<stage_t> stages;
  std::vector<std::string> calls;
  std::filesystem::path depth_assets, text_mask_assets;
  config::depth_model_info observed_model;
  std::string depth_adapter, text_mask_adapter;
  std::thread::id depth_thread, text_mask_thread;
  auto input_model = model();
  const auto expected_model = input_model;
  std::string adapter = "owned-adapter-" + std::string(96, 'a');
  const auto expected_adapter = adapter;
  hooks_t hooks;
  hooks.observe = [&](stage_t stage) {
    std::lock_guard lock(mutex);
    stages.push_back(stage);
  };
  hooks.prepare_depth = [&](const auto &assets, const auto &selected_model, const auto &selected_adapter) {
    gate.hold();
    {
      std::lock_guard lock(mutex);
      calls.emplace_back("depth");
      depth_assets = assets;
      observed_model = selected_model;
      depth_adapter = selected_adapter;
      depth_thread = std::this_thread::get_id();
    }
    return true;
  };
  hooks.prepare_text_mask = [&](const auto &assets, const auto &selected_adapter) {
    std::lock_guard lock(mutex);
    calls.emplace_back("text_mask");
    text_mask_assets = assets;
    text_mask_adapter = selected_adapter;
    text_mask_thread = std::this_thread::get_id();
    return true;
  };
  auto owner = access_t::start(input_model, adapter, std::move(hooks));
  release_gate_t release {gate};
  ASSERT_TRUE(gate.wait_entered());
  input_model = {"replacement", "replacement"};
  adapter = "replacement";
  gate.release();
  access_t::join(*owner);
  access_t::join(*owner);

  EXPECT_FALSE(gate.timed_out);
  EXPECT_EQ(calls, (std::vector<std::string> {"depth", "text_mask"}));
  EXPECT_EQ(stages, (std::vector<stage_t>(expected_stages.begin(), expected_stages.end())));
  EXPECT_EQ(observed_model.name, expected_model.name);
  EXPECT_EQ(observed_model.url, expected_model.url);
  EXPECT_EQ(depth_adapter, expected_adapter);
  EXPECT_EQ(text_mask_adapter, expected_adapter);
  EXPECT_FALSE(depth_assets.empty());
  EXPECT_EQ(depth_assets, text_mask_assets);
  EXPECT_EQ(depth_thread, text_mask_thread);
  EXPECT_NE(depth_thread, std::this_thread::get_id());
}

TEST(LiveModelPreparationTest, FailedDepthAndOptionalTextMaskStillFollowTheOriginalWorkerSequence) {
  for (const auto results : {std::pair {false, true}, std::pair {true, false}, std::pair {false, false}}) {
    SCOPED_TRACE(::testing::Message() << "depth=" << results.first << ", text mask=" << results.second);
    std::vector<stage_t> stages;
    std::vector<std::string> calls;
    hooks_t hooks;
    hooks.observe = [&](stage_t stage) {
      stages.push_back(stage);
    };
    hooks.prepare_depth = [&](const auto &, const auto &, const auto &) {
      calls.emplace_back("depth");
      return results.first;
    };
    hooks.prepare_text_mask = [&](const auto &, const auto &) {
      calls.emplace_back("text_mask");
      return results.second;
    };
    auto owner = access_t::start(model(), "adapter", std::move(hooks));
    access_t::join(*owner);
    EXPECT_EQ(calls, (std::vector<std::string> {"depth", "text_mask"}));
    EXPECT_EQ(stages, (std::vector<stage_t>(expected_stages.begin(), expected_stages.end())));
  }
}

TEST(LiveModelPreparationTest, DestructorJoinsAnAlreadyStartedDepthOperation) {
  operation_gate_t gate;
  std::atomic<unsigned> text_mask_calls {0};
  hooks_t hooks;
  hooks.prepare_depth = [&](const auto &, const auto &, const auto &) {
    gate.hold();
    return true;
  };
  hooks.prepare_text_mask = [&](const auto &, const auto &) {
    ++text_mask_calls;
    return true;
  };
  auto owner = access_t::start(model(), "adapter", std::move(hooks));
  release_gate_t release {gate};
  ASSERT_TRUE(gate.wait_entered());
  std::promise<void> entered, completed;
  auto entered_future = entered.get_future();
  auto completed_future = completed.get_future();
  joined_operation_t operation {gate};
  operation.thread = std::thread([&] {
    entered.set_value();
    owner.reset();
    completed.set_value();
  });
  ASSERT_EQ(entered_future.wait_for(3s), std::future_status::ready);
  EXPECT_EQ(completed_future.wait_for(0ms), std::future_status::timeout);
  gate.release();
  ASSERT_EQ(completed_future.wait_for(3s), std::future_status::ready);
  EXPECT_EQ(text_mask_calls.load(), 1u);
  EXPECT_FALSE(gate.timed_out);
}

TEST(LiveModelPreparationTest, ExplicitJoinWaitsForOptionalTextMaskAndCanBeRepeated) {
  operation_gate_t gate;
  hooks_t hooks;
  hooks.prepare_depth = [](const auto &, const auto &, const auto &) {
    return true;
  };
  hooks.prepare_text_mask = [&](const auto &, const auto &) {
    gate.hold();
    return false;
  };
  auto owner = access_t::start(model(), "adapter", std::move(hooks));
  release_gate_t release {gate};
  ASSERT_TRUE(gate.wait_entered());
  std::promise<void> entered, completed;
  auto entered_future = entered.get_future();
  auto completed_future = completed.get_future();
  joined_operation_t operation {gate};
  operation.thread = std::thread([&] {
    entered.set_value();
    access_t::join(*owner);
    completed.set_value();
  });
  ASSERT_EQ(entered_future.wait_for(3s), std::future_status::ready);
  EXPECT_EQ(completed_future.wait_for(0ms), std::future_status::timeout);
  gate.release();
  ASSERT_EQ(completed_future.wait_for(3s), std::future_status::ready);
  operation.thread.join();
  access_t::join(*owner);
  EXPECT_FALSE(gate.timed_out);
}

TEST(LiveModelPreparationTest, SequentialOwnersDoNotRetainPriorOperationsOrObservers) {
  operation_gate_t first_gate;
  std::atomic<unsigned> first_calls {0}, second_calls {0};
  std::vector<stage_t> first_stages, second_stages;
  hooks_t first_hooks;
  first_hooks.observe = [&](stage_t stage) {
    first_stages.push_back(stage);
  };
  first_hooks.prepare_depth = [&](const auto &, const auto &, const auto &) {
    ++first_calls;
    first_gate.hold();
    return true;
  };
  first_hooks.prepare_text_mask = [&](const auto &, const auto &) {
    ++first_calls;
    return true;
  };
  auto first_owner = access_t::start(model(), "first-adapter", std::move(first_hooks));
  release_gate_t release {first_gate};
  ASSERT_TRUE(first_gate.wait_entered());
  first_gate.release();
  access_t::join(*first_owner);
  first_owner.reset();
  ASSERT_EQ(first_calls.load(), 2u);
  ASSERT_EQ(first_stages, (std::vector<stage_t>(expected_stages.begin(), expected_stages.end())));
  std::string second_adapter;
  hooks_t second_hooks;
  second_hooks.observe = [&](stage_t stage) {
    second_stages.push_back(stage);
  };
  second_hooks.prepare_depth = [&](const auto &, const auto &, const auto &adapter) {
    ++second_calls;
    second_adapter = adapter;
    return false;
  };
  second_hooks.prepare_text_mask = [&](const auto &, const auto &) {
    ++second_calls;
    return true;
  };
  auto second_owner = access_t::start(model(), "second-adapter", std::move(second_hooks));
  access_t::join(*second_owner);
  EXPECT_EQ(second_calls.load(), 2u);
  EXPECT_EQ(first_calls.load(), 2u);
  EXPECT_EQ(second_adapter, "second-adapter");
  EXPECT_EQ(second_stages, (std::vector<stage_t>(expected_stages.begin(), expected_stages.end())));
  EXPECT_EQ(first_stages, (std::vector<stage_t>(expected_stages.begin(), expected_stages.end())));
  EXPECT_FALSE(first_gate.timed_out);
}
