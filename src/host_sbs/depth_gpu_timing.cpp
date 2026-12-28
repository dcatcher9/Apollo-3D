/**
 * @file src/host_sbs/depth_gpu_timing.cpp
 * @brief Nonblocking D3D11 timestamp and CUDA event rings for the depth estimator's diagnostics.
 */
#include "depth_gpu_timing.h"

#include "src/logging.h"
#include "src/sbs_perf.h"
#include "src/video_depth_estimator.h"

#include <algorithm>
#include <chrono>
#include <initializer_list>
#include <utility>

namespace models::host_sbs_depth_gpu_timing {
  namespace {
    // In the order of host_sbs_depth_field::stage_e.
    constexpr std::array<const char *, host_sbs_depth_field::stage_count> field_samples {
      "depth_field_cut_gpu",
      "depth_field_range_gpu",
      "depth_field_shape_gpu",
      "depth_field_limit_gpu",
      "depth_field_pull_gpu",
      "depth_field_height_gpu",
      "depth_field_eyes_gpu",
    };
  }  // namespace

  void d3d_ring_t::initialize(ID3D11Device *device, bool diagnostics_enabled) {
    if (!diagnostics_enabled) {
      return;
    }
    for (auto &slot : d3d_perf_slots) {
      D3D11_QUERY_DESC desc {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
      if (FAILED(device->CreateQuery(&desc, &slot.disjoint))) {
        BOOST_LOG(warning) << "Depth D3D11 timing unavailable: could not create disjoint query.";
        return;
      }
      desc.Query = D3D11_QUERY_TIMESTAMP;
      const auto create = [&](Microsoft::WRL::ComPtr<ID3D11Query> &query) {
        return SUCCEEDED(device->CreateQuery(&desc, query.ReleaseAndGetAddressOf()));
      };
      if (!create(slot.post_start) || !std::ranges::all_of(slot.field, create) || !create(slot.text_start) ||
          !create(slot.text_end) || !create(slot.post_end) || !create(slot.pre_start) || !create(slot.pre_end)) {
        BOOST_LOG(warning) << "Depth D3D11 timing unavailable: could not create timestamp queries.";
        return;
      }
    }
    d3d_perf_ready = true;
  }

  void d3d_ring_t::resolve(
    ID3D11DeviceContext *context,
    const std::shared_ptr<models::host_sbs_telemetry::collector> &telemetry_performance
  ) {
    if (!d3d_perf_ready) {
      return;
    }
    for (auto &slot : d3d_perf_slots) {
      if (!slot.pending) {
        continue;
      }
      D3D11_QUERY_DATA_TIMESTAMP_DISJOINT timing {};
      const auto ready = context->GetData(
        slot.disjoint.Get(),
        &timing,
        sizeof(timing),
        D3D11_ASYNC_GETDATA_DONOTFLUSH
      );
      if (ready == S_FALSE) {
        continue;
      }
      if (FAILED(ready)) {
        slot.pending = false;
        continue;
      }

      // The marks this frame has, in the order they were recorded. One that is not ready keeps the
      // whole slot pending; one earlier than its predecessor makes the slot worthless.
      bool not_ready = false;
      bool usable = true;
      UINT64 previous = 0;
      const auto read = [&](const Microsoft::WRL::ComPtr<ID3D11Query> &query) {
        UINT64 ticks = 0;
        const auto status = context->GetData(query.Get(), &ticks, sizeof(ticks), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        not_ready = not_ready || status == S_FALSE;
        usable = usable && status == S_OK && ticks >= previous;
        previous = ticks;
        return ticks;
      };
      const auto post_start = read(slot.post_start);
      std::array<UINT64, host_sbs_depth_field::stage_count + 1u> field {};
      if (slot.has_field) {
        std::ranges::transform(slot.field, field.begin(), read);
      }
      const auto text_start = slot.has_text ? read(slot.text_start) : 0u;
      const auto text_end = slot.has_text ? read(slot.text_end) : 0u;
      const auto post_end = read(slot.post_end);
      const auto pre_start = read(slot.pre_start);
      const auto pre_end = read(slot.pre_end);
      if (not_ready) {
        continue;
      }
      slot.pending = false;
      if (!usable || timing.Disjoint || timing.Frequency == 0) {
        continue;
      }

      const auto add_sample = [&](const char *stage, const UINT64 begin, const UINT64 end) {
        const double ms = static_cast<double>(end - begin) * 1000.0 / static_cast<double>(timing.Frequency);
        sbs_perf::add_sample_ms_if_current(stage, ms, slot.perf_generation);
        return ms;
      };
      if (slot.has_post) {
        const double ms = add_sample("depth_postprocess_gpu", post_start, post_end);
        if (telemetry_performance) {
          telemetry_performance->record(models::host_sbs_telemetry::stage::postprocess, ms, std::chrono::steady_clock::now());
        }
      }
      if (slot.has_field) {
        for (std::size_t stage = 0; stage < host_sbs_depth_field::stage_count; ++stage) {
          add_sample(field_samples[stage], field[stage], field[stage + 1u]);
        }
        if (slot.has_text) {
          // From the first pass of the depth field to the last one of the text.
          add_sample("depth_parallax_gpu", field.front(), text_end);
          add_sample("depth_history_gpu", field.back(), text_start);
          add_sample("depth_parallax_subtitle_gpu", text_start, text_end);
        }
      }
      if (slot.has_pre) {
        const double ms = add_sample("depth_preprocess_gpu", pre_start, pre_end);
        if (telemetry_performance) {
          telemetry_performance->record(models::host_sbs_telemetry::stage::preprocess, ms, std::chrono::steady_clock::now());
        }
      }
    }
  }

  d3d_slot_t *d3d_ring_t::begin(
    ID3D11DeviceContext *context,
    const std::shared_ptr<models::host_sbs_telemetry::collector> &telemetry_performance,
    bool has_post,
    bool has_pre
  ) {
    resolve(context, telemetry_performance);
    if (!d3d_perf_ready) {
      return nullptr;
    }
    for (std::size_t i = 0; i < d3d_perf_slots.size(); ++i) {
      const std::size_t index = (d3d_perf_next + i) % d3d_perf_slots.size();
      auto &slot = d3d_perf_slots[index];
      if (slot.pending) {
        continue;
      }
      d3d_perf_next = (index + 1) % d3d_perf_slots.size();
      slot.has_post = has_post;
      slot.has_field = false;
      slot.has_text = false;
      slot.has_pre = has_pre;
      slot.perf_generation = sbs_perf::generation();
      context->Begin(slot.disjoint.Get());
      context->End(slot.post_start.Get());
      return &slot;
    }
    return nullptr;  // Never stall the encode thread merely to collect telemetry.
  }

  cuda_event_ring_t::resolution_t cuda_event_ring_t::try_resolve(const int slot, cuda_driver_api &cuda) {
    if (!busy[slot] || !cuda.cuEventQuery) {
      return {};
    }
    const CUresult query = cuda.cuEventQuery(stop[slot]);
    if (query == CUDA_ERROR_NOT_READY) {
      return {};
    }
    if (query != CUDA_SUCCESS) {
      return {.failure = cuda_event_failure_t {"diagnostic timing-event query", query}};
    }
    float ms = 0.0f;
    const CUresult elapsed = cuda.cuEventElapsedTime ?
                               cuda.cuEventElapsedTime(
                                 &ms, start[slot], stop[slot]
                               ) :
                               static_cast<CUresult>(-1);
    if (elapsed != CUDA_SUCCESS) {
      return {.failure = cuda_event_failure_t {"diagnostic timing-event elapsed query", elapsed}};
    }
    busy[slot] = false;
    return {.elapsed_ms = ms};
  }

  std::optional<cuda_event_failure_t> cuda_event_ring_t::record_start(
    const int slot,
    CUstream stream,
    cuda_driver_api &cuda
  ) {
    if (!start[slot]) {
      const CUresult created = cuda.cuEventCreate(
        &start[slot], CU_EVENT_DEFAULT
      );
      if (created != CUDA_SUCCESS) {
        return cuda_event_failure_t {"diagnostic timing-event creation", created};
      }
    }
    if (!stop[slot]) {
      const CUresult created = cuda.cuEventCreate(
        &stop[slot], CU_EVENT_DEFAULT
      );
      if (created != CUDA_SUCCESS) {
        return cuda_event_failure_t {"diagnostic timing-event creation", created};
      }
    }
    const CUresult recorded = cuda.cuEventRecord(start[slot], stream);
    if (recorded != CUDA_SUCCESS) {
      return cuda_event_failure_t {"diagnostic timing-event start record", recorded};
    }
    return std::nullopt;
  }

  std::optional<cuda_event_failure_t> cuda_event_ring_t::record_stop(
    const int slot,
    CUstream stream,
    cuda_driver_api &cuda
  ) {
    const CUresult recorded = cuda.cuEventRecord ?
                                cuda.cuEventRecord(stop[slot], stream) :
                                static_cast<CUresult>(-1);
    if (recorded != CUDA_SUCCESS) {
      return cuda_event_failure_t {"diagnostic timing-event stop record", recorded};
    }
    busy[slot] = true;
    head = (head + 1) % slot_count;
    return std::nullopt;
  }

  bool cuda_event_ring_t::destroy_events(cuda_driver_api &cuda) {
    for (int i = 0; i < slot_count; i++) {
      for (auto event : {
             std::pair<CUevent *, const char *> {&start[i], "start"},
             std::pair<CUevent *, const char *> {&stop[i], "stop"},
           }) {
        if (!*event.first) {
          continue;
        }
        const bool destroy_api_available = cuda.cuEventDestroy != nullptr;
        const CUresult destroyed = destroy_api_available ?
                                     cuda.cuEventDestroy(*event.first) :
                                     static_cast<CUresult>(-1);
        if (detail::teardown_cuda_handle_may_be_forgotten(
              true,
              destroy_api_available,
              destroyed == CUDA_SUCCESS
            )) {
          *event.first = nullptr;
          continue;
        }
        // Keep the failed raw handle non-null. CUevent has no value destructor, so estimator
        // destruction deliberately leaks this and every later event together with retained
        // operands. Do not issue another CUDA teardown call after a possibly deferred fault.
        BOOST_LOG(warning)
          << "Depth-estimator diagnostic " << event.second << " event " << i
          << " destroy failed: result=" << destroyed
          << "; retaining CUDA operands and quarantining participating contexts.";
        return false;
      }
    }
    return true;
  }
}  // namespace models::host_sbs_depth_gpu_timing
