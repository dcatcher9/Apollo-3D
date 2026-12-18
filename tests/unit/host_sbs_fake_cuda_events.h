/**
 * @file tests/unit/host_sbs_fake_cuda_events.h
 * @brief A fake CUDA driver table for the event and stream-query calls of the Host 3D collaborators.
 */
#pragma once

#include <src/cuda_driver_api.h>

#include <cstdint>
#include <string>

namespace host_sbs_fake_cuda {
  // What the fake driver returns and what it was asked to do. A test resets it with
  // `fake_events = {}` before it builds the table.
  struct fake_events_t {
    int created = 0;
    int records = 0;
    int event_queries = 0;
    int stream_queries = 0;
    int destroyed = 0;
    CUresult create_result = CUDA_SUCCESS;
    CUresult record_result = CUDA_SUCCESS;
    CUresult query_result = CUDA_SUCCESS;
    CUresult stream_query_result = CUDA_SUCCESS;
    CUresult elapsed_result = CUDA_SUCCESS;
    CUresult destroy_result = CUDA_SUCCESS;
    // cuEventCreate reports success without an event.
    bool create_returns_no_event = false;
    // Every call in order, one letter each: C create, R record, Q event query, S stream query,
    // E elapsed time, D destroy.
    std::string calls;
  };
  // Not thread_local: an inline thread_local with a constructor links twice under MinGW, and the
  // tests that use it run on one thread.
  inline fake_events_t fake_events;

  inline cuda_driver_api fake_event_api() {
    cuda_driver_api api;
    api.cuEventCreate = [](CUevent *event, unsigned int) -> CUresult {
      fake_events.calls += 'C';
      if (fake_events.create_result != CUDA_SUCCESS) {
        return fake_events.create_result;
      }
      if (fake_events.create_returns_no_event) {
        return CUDA_SUCCESS;
      }
      *event = reinterpret_cast<CUevent>(static_cast<std::uintptr_t>(0x1000 + ++fake_events.created));
      return CUDA_SUCCESS;
    };
    api.cuEventRecord = [](CUevent, CUstream) -> CUresult {
      fake_events.calls += 'R';
      ++fake_events.records;
      return fake_events.record_result;
    };
    api.cuEventQuery = [](CUevent) -> CUresult {
      fake_events.calls += 'Q';
      ++fake_events.event_queries;
      return fake_events.query_result;
    };
    api.cuStreamQuery = [](CUstream) -> CUresult {
      fake_events.calls += 'S';
      ++fake_events.stream_queries;
      return fake_events.stream_query_result;
    };
    api.cuEventElapsedTime = [](float *ms, CUevent, CUevent) -> CUresult {
      fake_events.calls += 'E';
      *ms = 2.5f;
      return fake_events.elapsed_result;
    };
    api.cuEventDestroy = [](CUevent) -> CUresult {
      fake_events.calls += 'D';
      ++fake_events.destroyed;
      return fake_events.destroy_result;
    };
    return api;
  }
}  // namespace host_sbs_fake_cuda
