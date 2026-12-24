/**
 * @file src/platform/windows/sbs_gpu_timer_ring.h
 * @brief The ring of Direct3D 11 timestamp queries that times a Host SBS conversion's GPU stages.
 */
#pragma once
// Diagnostics only. The ring owns the queries, which slot is in flight and the nonblocking read
// of finished slots. It holds no device, no context and no reference into the converter: every
// call is handed the raw context it issues its commands on, and resolve() hands each finished
// measurement to the caller, which decides where it is recorded. The converter keeps every mark
// call beside the GPU commands it brackets.

// standard includes
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

// platform includes
#include <d3d11.h>

// local includes
#include "display.h"
#include "src/logging.h"

namespace platf::dxgi {
  using d3d_query_t = util::safe_ptr<ID3D11Query, Release<ID3D11Query>>;

  class sbs_gpu_timer_ring_t {
  public:
    /// A conversion that finds every slot still in flight is not timed.
    static constexpr std::size_t ring_size = 16;

    /// One conversion's queries. The converter holds a pointer from begin() to end() and passes
    /// it to the marks; a null pointer makes every mark a no-op.
    struct slot_t {
      d3d_query_t disjoint;
      d3d_query_t start;
      d3d_query_t matched_copy_start;
      d3d_query_t matched_copy_end;
      d3d_query_t warp_start;
      d3d_query_t blur_start, blur_end;
      bool has_blur = false;
      d3d_query_t warp_end;
      d3d_query_t convert_end;
      bool pending = false;
      bool matched_copy_started = false;
      bool matched_copy_ended = false;
      bool has_matched_copy = false;
      bool has_sbs_composite = false;
      std::uint64_t perf_generation = 0;
    };

    /// One finished, valid slot. A duration is a measurement only where its flag says so:
    /// the matched copy when a CopyResource was submitted, the warp when the conversion drew
    /// an SBS composite. The output duration is always one.
    struct sample_t {
      bool has_matched_copy = false;
      bool has_sbs_composite = false;
      double matched_copy_ms = 0.0;
      double blur_ms = -1.0;
      double warp_ms = 0.0;
      double output_ms = 0.0;
      std::uint64_t perf_generation = 0;  ///< What begin() was given for this slot.
    };

    /// Releases every query and, when `enabled`, creates the ring's queries on `device`. A query
    /// that cannot be created leaves timing off: begin() then returns null and nothing else
    /// changes.
    void initialize(ID3D11Device *device, bool enabled) {
      using namespace std::literals;
      ready_ = false;
      next_ = 0;
      for (auto &slot : slots_) {
        slot = {};
      }
      if (!enabled) {
        return;
      }

      for (auto &slot : slots_) {
        D3D11_QUERY_DESC desc {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        if (FAILED(device->CreateQuery(&desc, &slot.disjoint))) {
          BOOST_LOG(warning) << "Host SBS GPU timing unavailable: could not create disjoint query."sv;
          return;
        }
        desc.Query = D3D11_QUERY_TIMESTAMP;
        if (FAILED(device->CreateQuery(&desc, &slot.start)) || FAILED(device->CreateQuery(&desc, &slot.matched_copy_start)) || FAILED(device->CreateQuery(&desc, &slot.matched_copy_end)) || FAILED(device->CreateQuery(&desc, &slot.warp_start)) || FAILED(device->CreateQuery(&desc, &slot.blur_start)) || FAILED(device->CreateQuery(&desc, &slot.blur_end)) || FAILED(device->CreateQuery(&desc, &slot.warp_end)) || FAILED(device->CreateQuery(&desc, &slot.convert_end))) {
          BOOST_LOG(warning) << "Host SBS GPU timing unavailable: could not create timestamp queries."sv;
          return;
        }
      }
      ready_ = true;
    }

    /// Every query was created; false until initialize() succeeds with timing enabled.
    [[nodiscard]] bool ready() const noexcept {
      return ready_;
    }

    /// Slots ended and not yet read.
    [[nodiscard]] std::size_t pending_count() const noexcept {
      return static_cast<std::size_t>(std::count_if(slots_.begin(), slots_.end(), [](const auto &slot) {
        return slot.pending;
      }));
    }

    /// Reads every finished slot without flushing or waiting and calls `sink(const sample_t &)`
    /// for each valid one. A slot with any query not ready stays pending, untouched, for a later
    /// call. A slot whose read fails, or whose interval was disjoint or out of order, is freed
    /// without a sample.
    template<class Sink>
    void resolve(ID3D11DeviceContext *context, Sink &&sink) {
      if (!ready_) {
        return;
      }
      for (auto &slot : slots_) {
        if (!slot.pending) {
          continue;
        }
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT timing {};
        const auto ready = context->GetData(slot.disjoint.get(), &timing, sizeof(timing), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (ready == S_FALSE) {
          continue;
        }
        if (ready != S_OK) {
          slot.pending = false;
          continue;
        }

        UINT64 start = 0;
        UINT64 matched_copy_start = 0;
        UINT64 matched_copy_end = 0;
        UINT64 warp_start = 0;
        UINT64 blur_start = 0, blur_end = 0;
        UINT64 warp_end = 0;
        UINT64 convert_end = 0;
        const auto start_status = context->GetData(slot.start.get(), &start, sizeof(start), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        const auto matched_copy_start_status = context->GetData(slot.matched_copy_start.get(), &matched_copy_start, sizeof(matched_copy_start), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        const auto matched_copy_status = context->GetData(slot.matched_copy_end.get(), &matched_copy_end, sizeof(matched_copy_end), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        const auto warp_start_status = context->GetData(slot.warp_start.get(), &warp_start, sizeof(warp_start), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        const auto blur_begin_status = slot.has_blur ? context->GetData(slot.blur_start.get(), &blur_start, sizeof(blur_start), D3D11_ASYNC_GETDATA_DONOTFLUSH) : S_OK;
        const auto blur_end_status = slot.has_blur ? context->GetData(slot.blur_end.get(), &blur_end, sizeof(blur_end), D3D11_ASYNC_GETDATA_DONOTFLUSH) : S_OK;
        if (blur_begin_status == S_FALSE || blur_end_status == S_FALSE) continue;
        const auto warp_status = context->GetData(slot.warp_end.get(), &warp_end, sizeof(warp_end), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        const auto convert_status = context->GetData(slot.convert_end.get(), &convert_end, sizeof(convert_end), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (start_status == S_FALSE || matched_copy_start_status == S_FALSE || matched_copy_status == S_FALSE || warp_start_status == S_FALSE || warp_status == S_FALSE || convert_status == S_FALSE) {
          continue;
        }
        if (start_status != S_OK || matched_copy_start_status != S_OK || matched_copy_status != S_OK || warp_start_status != S_OK || warp_status != S_OK || convert_status != S_OK) {
          slot.pending = false;
          continue;
        }
        if (!timing.Disjoint && timing.Frequency > 0 && matched_copy_start >= start && matched_copy_end >= matched_copy_start && warp_start >= matched_copy_end && warp_end >= warp_start && convert_end >= warp_end) {
          const double to_ms = 1000.0 / static_cast<double>(timing.Frequency);
          // The copy interval starts at its own mark, not at the slot's start: work the converter
          // did before the copy is not part of it.
          sink(sample_t {
            .has_matched_copy = slot.has_matched_copy,
            .has_sbs_composite = slot.has_sbs_composite,
            .matched_copy_ms = static_cast<double>(matched_copy_end - matched_copy_start) * to_ms,
            .blur_ms = slot.has_blur && blur_begin_status == S_OK && blur_end_status == S_OK &&
                       blur_end >= blur_start ? static_cast<double>(blur_end - blur_start) * to_ms : -1.0,
            .warp_ms = static_cast<double>(warp_end - warp_start) * to_ms,
            .output_ms = static_cast<double>(convert_end - warp_end) * to_ms,
            .perf_generation = slot.perf_generation,
          });
        }
        slot.pending = false;
      }
    }

    /// Opens the next free slot for one conversion: begins its disjoint query and marks its start.
    /// Null when timing is off or every slot is still in flight; it never waits for one.
    [[nodiscard]] slot_t *begin(ID3D11DeviceContext *context, std::uint64_t perf_generation) {
      if (!ready_) {
        return nullptr;
      }
      for (std::size_t i = 0; i < slots_.size(); ++i) {
        const std::size_t index = (next_ + i) % slots_.size();
        auto &slot = slots_[index];
        if (slot.pending) {
          continue;
        }
        next_ = (index + 1) % slots_.size();
        slot.matched_copy_started = false;
        slot.matched_copy_ended = false;
        slot.has_matched_copy = false;
        slot.has_sbs_composite = false;
        slot.has_blur = false;
        slot.perf_generation = perf_generation;
        context->Begin(slot.disjoint.get());
        context->End(slot.start.get());
        return &slot;
      }
      return nullptr;  // GPU is more than one timing-ring behind; never stall the encode thread.
    }

    /// Marks the start of the matched copy, once per slot.
    static void mark_matched_copy_start(ID3D11DeviceContext *context, slot_t *slot) {
      if (slot && !slot->matched_copy_started) {
        slot->matched_copy_started = true;
        context->End(slot->matched_copy_start.get());
      }
    }

    /// Marks the end of the matched copy, once per slot; `submitted` when a CopyResource was
    /// issued inside the interval.
    static void mark_matched_copy_end(ID3D11DeviceContext *context, slot_t *slot, bool submitted) {
      if (slot) {
        if (slot->matched_copy_ended) {
          // Preserve the fact that CopyResource was submitted if a later authority/result path
          // closes the logical copy as rejected. A timestamp query must be ended exactly once.
          slot->has_matched_copy = slot->has_matched_copy || submitted;
          return;
        }
        // Skipped copies still close every query in the timing tuple, but only an actual
        // CopyResource interval is published as matched_frame_copy_gpu.
        mark_matched_copy_start(context, slot);
        slot->matched_copy_ended = true;
        slot->has_matched_copy = slot->has_matched_copy || submitted;
        context->End(slot->matched_copy_end.get());
      }
    }

    /// Marks the start of the warp; `has_sbs_composite` when the conversion draws one.
    static void mark_warp_start(ID3D11DeviceContext *context, slot_t *slot, bool has_sbs_composite) {
      if (slot) {
        slot->has_sbs_composite = has_sbs_composite;
        context->End(slot->warp_start.get());
      }
    }

    static void mark_warp_end(ID3D11DeviceContext *context, slot_t *slot) {
      if (slot) {
        context->End(slot->warp_end.get());
      }
    }

    /// Marks the end of the conversion and closes the slot; it is pending until resolve() reads it.
    static void end(ID3D11DeviceContext *context, slot_t *slot) {
      if (!slot) {
        return;
      }
      context->End(slot->convert_end.get());
      context->End(slot->disjoint.get());
      slot->pending = true;
    }

  private:
    std::array<slot_t, ring_size> slots_;
    std::size_t next_ = 0;
    bool ready_ = false;
  };
}  // namespace platf::dxgi
