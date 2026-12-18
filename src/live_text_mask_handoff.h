/**
 * @file src/live_text_mask_handoff.h
 * @brief Single-owner transfer of a warmed optional text mask context to a live stream.
 */
#pragma once

#include <chrono>
#include <future>
#include <memory>
#include <utility>

namespace models::detail {
  // Only the renderer touches the future. The worker owns everything needed to finish,
  // including the result's cleanup if its renderer has already been retired.
  template<class T>
  class live_text_mask_handoff_t {
  public:
    template<class Build, class Wake>
    std::packaged_task<void()> make_worker(Build build, Wake wake) {
      std::packaged_task<T()> prepare(std::move(build));
      lifetime_ = std::make_shared<owner_t>();
      result_ = prepare.get_future();
      return std::packaged_task<void()>(
        [prepare = std::move(prepare), wake = std::move(wake), owner = std::weak_ptr(lifetime_)]() mutable {
          // A user may have switched modes many times during one cold engine build.
          if (owner.expired()) {
            return;
          }
          prepare();
          // Exceptions are also published before notifying the retained-frame owner.
          if (!owner.expired()) {
            wake();
          }
        }
      );
    }

    [[nodiscard]] bool ready() const {
      return result_.valid() && result_.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }

    T take_if_idle(bool busy) {
      return !busy && ready() ? result_.get() : T {};
    }

  private:
    struct owner_t {};
    std::shared_ptr<owner_t> lifetime_;
    std::future<T> result_;
  };
}  // namespace models::detail
