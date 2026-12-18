/**
 * @file src/host_sbs/root_completion.h
 * @brief The completion event of the depth estimator's joined CUDA root and its readiness queries.
 */
#pragma once

#include "publication_readback.h"
#include "src/cuda_driver_api.h"
#include "src/video_depth_estimator.h"

#include <chrono>
#include <cstdint>
#include <optional>

namespace models::host_sbs_root_completion {
  // CUDA's CU_EVENT_DISABLE_TIMING flag. The local driver shim intentionally exposes only the
  // small ABI surface the estimator needs, so the readiness-only flag is kept beside its one use.
  inline constexpr unsigned int cuda_event_disable_timing = 0x2u;

  using readiness_e = detail::async_stream_readiness_e;

  // Only CUDA_ERROR_NOT_READY is the retryable busy state; every other failure is final.
  [[nodiscard]] constexpr readiness_e readiness_of(const CUresult result) noexcept {
    if (result == CUDA_SUCCESS) {
      return readiness_e::ready;
    }
    if (result == CUDA_ERROR_NOT_READY) {
      return readiness_e::busy;
    }
    return readiness_e::failed;
  }

  // One nonblocking readiness query. Without `attempted` no CUDA call was made, because the
  // state or the driver export the query needs was missing, and `readiness` is failed.
  struct query_t {
    bool attempted = false;
    CUresult result = CUDA_SUCCESS;
    readiness_e readiness = readiness_e::failed;
  };

  enum class creation_e : std::uint8_t {
    created,  // Event polling is available.
    api_incomplete,  // The driver lacks an event export; no CUDA call was made.
    failed,  // cuEventCreate failed or returned no event; the owner releases what it left.
  };

  struct creation_t {
    creation_e outcome;
    CUresult result;  // The cuEventCreate result unless the API was incomplete.
  };

  // The joined completion event is recorded after the single root stream has issued both child
  // branches and every interop-unmap tail. A ready event therefore proves the same resource
  // release boundary as the conservative full-stream query without exposing either branch.
  //
  // Every call runs on the owner's thread with the owner's CUDA context current, and under
  // whatever lock the owner holds; this class takes none. It owns the event, whether the pending
  // root recorded it, and the wake that waits on it. It returns every CUDA result and keeps no
  // failure state: the owner decides what a failure means for the estimator. Its destructor
  // makes no CUDA call, so the owner's teardown releases the wake stream and then the event, and
  // an owner that cannot prove the stream idle simply leaves both handles behind.
  class root_completion_t {
  public:
    // Creates the event once, when the estimator is built. Any earlier pending record is
    // forgotten and event polling is available only after `created`.
    creation_t create_event(cuda_driver_api &cuda) noexcept {
      pending_recorded_ = false;
      poll_available_ = false;
      if (!cuda.cuEventCreate || !cuda.cuEventRecord || !cuda.cuEventQuery || !cuda.cuEventDestroy) {
        return {creation_e::api_incomplete, CUDA_SUCCESS};
      }
      const CUresult created = cuda.cuEventCreate(&event_, cuda_event_disable_timing);
      if (created != CUDA_SUCCESS || !event_) {
        return {creation_e::failed, created};
      }
      poll_available_ = true;
      return {creation_e::created, created};
    }

    // Whether completion is proven by the event. Otherwise the owner proves it with one
    // full-stream query and cannot wait for it.
    [[nodiscard]] bool poll_available() const noexcept {
      return poll_available_;
    }

    // Whether the pending root's completion event is on the stream.
    [[nodiscard]] bool pending_recorded() const noexcept {
      return pending_recorded_;
    }

    // Whether any root of this estimator recorded the event.
    [[nodiscard]] bool ever_recorded() const noexcept {
      return ever_recorded_;
    }

    // The pending root was consumed or abandoned.
    void clear_pending() noexcept {
      pending_recorded_ = false;
    }

    // Records the event behind everything already issued on `stream`. A missing event, stream
    // or driver export reports -1 without a CUDA call. After any failure the pending root has no
    // recorded event, so query_event refuses to answer for it.
    [[nodiscard]] CUresult record(cuda_driver_api &cuda, const CUstream stream) noexcept {
      pending_recorded_ = false;
      const CUresult result = event_ && stream && cuda.cuEventRecord ?
                                cuda.cuEventRecord(event_, stream) :
                                static_cast<CUresult>(-1);
      if (result != CUDA_SUCCESS) {
        return result;
      }
      pending_recorded_ = true;
      ever_recorded_ = true;
      return result;
    }

    // Whether the pending root's recorded event has completed.
    [[nodiscard]] query_t query_event(cuda_driver_api &cuda) const noexcept {
      if (!cuda.cuEventQuery || !event_ || !pending_recorded_) {
        return {};
      }
      const CUresult result = cuda.cuEventQuery(event_);
      return {true, result, readiness_of(result)};
    }

    // Whether everything issued on `stream` has completed: the proof used when event polling
    // is unavailable, and the owner's admission check.
    [[nodiscard]] static query_t query_stream(cuda_driver_api &cuda, const CUstream stream) noexcept {
      if (!stream || !cuda.cuStreamQuery) {
        return {};
      }
      const CUresult result = cuda.cuStreamQuery(stream);
      return {true, result, readiness_of(result)};
    }

    [[nodiscard]] bool notification_callback_pending() const noexcept {
      return notification_.callback_pending();
    }

    // Asks for a wake when the recorded event completes. The wake is a hint; only another
    // query proves completion.
    std::optional<CUresult> arm_notification(cuda_driver_api &cuda) {
      return notification_.arm(cuda, event_);
    }

    bool wait_for_notification(const std::chrono::steady_clock::time_point deadline) noexcept {
      return notification_.wait_until(deadline);
    }

    // Teardown, first step: destroys the wake's stream if one was created.
    [[nodiscard]] bool release_notification_stream(cuda_driver_api &cuda) noexcept {
      return notification_.destroy_stream(cuda);
    }

    // Teardown, second step: destroys the event if one exists and ends event polling. Reports
    // CUDA_SUCCESS without a CUDA call when there is none, so it may be repeated. A failed
    // destroy keeps the handle; a driver without the export reports -1.
    [[nodiscard]] CUresult release_event(cuda_driver_api &cuda) noexcept {
      pending_recorded_ = false;
      poll_available_ = false;
      if (!event_) {
        return CUDA_SUCCESS;
      }
      const CUresult result = cuda.cuEventDestroy ?
                                cuda.cuEventDestroy(event_) :
                                static_cast<CUresult>(-1);
      if (result == CUDA_SUCCESS) {
        event_ = nullptr;
      }
      return result;
    }

  private:
    CUevent event_ = nullptr;
    host_sbs_publication_readback::inference_completion_notification_t notification_;
    bool pending_recorded_ = false;
    bool poll_available_ = false;
    bool ever_recorded_ = false;
  };
}  // namespace models::host_sbs_root_completion
