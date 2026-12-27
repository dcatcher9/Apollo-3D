// SPDX-License-Identifier: GPL-3.0-only
// The export ring (docs/reshade-sbs.md, GPU handoff contract, owns the protocol):
// its wire helpers, the transfer and pause-class rules, the export colour and
// source descriptions, one ring's slots and GPU resources (generation_t), and
// export_ring, the slot owner and wire producer that publisher_t holds.
#pragma once
#include "../exporter_base.h"
#include "../game3d_pool_submit.h"
#include "src/reshade_bridge_strength.h"

#include <condition_variable>
#include <functional>

namespace sunshine_exporter {
  inline bool exchange_state(wire::slot_t &slot, std::uint64_t generation, wire::slot_state desired, wire::slot_state expected) {
    const auto prior = wire::slot_control(generation, expected);
    return static_cast<std::uint64_t>(InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&slot.control), static_cast<LONG64>(wire::slot_control(generation, desired)), static_cast<LONG64>(prior))) == prior;
  }

  inline void store_state(wire::slot_t &slot, std::uint64_t generation, wire::slot_state state) {
    InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&slot.control), static_cast<LONG64>(wire::slot_control(generation, state)));
  }

  inline std::uint64_t read_nonce(wire::shared_state_t &shared) {
    return static_cast<std::uint64_t>(InterlockedCompareExchange64(
      reinterpret_cast<volatile LONG64 *>(&shared.consumer_nonce),
      0,
      0
    ));
  }

  // The capabilities of the consumer answering nonce, zero for a replaced one
  // (wire::answered_capabilities).
  inline std::uint32_t read_capabilities(wire::shared_state_t &shared, std::uint64_t nonce) {
    const auto answered = static_cast<std::uint64_t>(InterlockedCompareExchange64(
      reinterpret_cast<volatile LONG64 *>(&shared.capability_nonce), 0, 0));
    const auto bits = static_cast<std::uint32_t>(InterlockedCompareExchange(
      reinterpret_cast<volatile LONG *>(&shared.consumer_capabilities), 0, 0));
    return wire::answered_capabilities(nonce, answered, bits);
  }

  // The protocol the consumer answering nonce declared, zero for a replaced
  // one or one that declared none (wire::answered_protocol).
  inline std::uint32_t read_consumer_protocol(wire::shared_state_t &shared, std::uint64_t nonce) {
    const auto answered = static_cast<std::uint64_t>(InterlockedCompareExchange64(
      reinterpret_cast<volatile LONG64 *>(&shared.capability_nonce), 0, 0));
    const auto protocol = static_cast<std::uint32_t>(InterlockedCompareExchange(
      reinterpret_cast<volatile LONG *>(&shared.consumer_protocol), 0, 0));
    return wire::answered_protocol(nonce, answered, protocol);
  }

  // What the consumer answering nonce scales the game's own strength by, one
  // for a consumer that asked for nothing (wire::answered_strength_scale).
  inline float read_strength_scale(wire::shared_state_t &shared, std::uint64_t nonce) {
    const auto request = wire::read_strength(shared);
    return wire::answered_strength_scale(nonce, request.nonce, request.milli);
  }

  // The export transfer of an HDR swapchain for the answered consumer's
  // capabilities (docs/reshade-sbs.md, PQ wire transfer): 10-bit PQ for an
  // HDR10 source, whose every protocol 4 consumer accepts PQ, and for a native
  // scRGB source when the consumer encodes HDR10 PQ (consumer_stream_pq).
  // A native scRGB source stays FP16 scRGB for any other consumer.
  inline bool exports_pq(api::color_space source, std::uint32_t capabilities) {
    return source == api::color_space::hdr10_pq ||
      (source == api::color_space::scrgb && (capabilities & wire::consumer_stream_pq) != 0);
  }

  // C3: whether this Present's render may be exported to the consumer read at
  // export (consumer_pq: exports_pq for it). A native render chose its
  // transfer from the consumer it read before rendering (pq_requested), so
  // it is exported only while the consumer answers the same, in either
  // direction; otherwise the next Present renders for the new consumer and
  // no ring of the other transfer is created.
  inline bool transfer_current(bool pq_requested, bool consumer_pq) {
    return consumer_pq == pq_requested;
  }

  // The export pauses whose origin is the host, the game or the player rather
  // than a fault (tools/reshade/README.md, the readiness report): a host that
  // is absent, attached or replaced, a game out of focus, reset,
  // presenting without a render or changing its colour space, and a
  // swapchain, renderer or frame not yet prepared. Each pause is logged as
  // "export inactive (reason, routine|fault)"; every other reason, a new one
  // included, is a fault. game3d_log_report.py reads the class.
  inline constexpr std::array<std::string_view, 11> routine_export_pauses{
    "no_consumer", "ring_replaced", "consumer_transfer_changed", "not_foreground",
    "runtime_reset", "runtime_gone", "present_without_render", "color_space_changed", "swapchain_unknown",
    "renderer_preparing", "frame_not_prepared"};
  constexpr const char *export_pause_class(std::string_view reason) {
    for (const auto routine : routine_export_pauses)
      if (routine == reason) return "routine";
    return "fault";
  }
  static_assert(std::string_view(export_pause_class("ring_replaced")) == "routine" &&
    std::string_view(export_pause_class("device_removed")) == "fault" && std::string_view(export_pause_class("")) == "fault");

  // The colour space a transfer's export is encoded in (the overlay's target).
  inline api::color_space export_space(wire::transfer transfer) {
    return transfer == wire::transfer::srgb ? api::color_space::srgb :
      transfer == wire::transfer::pq ? api::color_space::hdr10_pq : api::color_space::scrgb;
  }

  struct export_color_t {
    api::color_space input = api::color_space::unknown;
    wire::transfer output = wire::transfer::srgb;
  };



  struct source_t {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    export_color_t color;
    std::uint64_t adapter = 0;
    HWND window = nullptr;
  };
  // Everything a generation's ring textures depend on, besides the consumer.
  inline bool same_ring(const source_t &a, const source_t &b) {
    return a.width == b.width && a.height == b.height && a.format == b.format && a.adapter == b.adapter &&
      a.color.input == b.color.input && a.color.output == b.color.output && a.window == b.window;
  }

  // Why a presentation carries no depth, for the SBS output counters. unavailable: the
  // provider had none this Present (source switch, FG toggle, expiry). The reuse reasons
  // are a generated/pending frame the provider did give depth, refused here because the
  // previous presentation had none or resolved its scene for another source.
  enum class depth_gap : unsigned char { none, unavailable, reuse_after_gap, reuse_other_source };
  // One Game 3D publication's contribution to the SBS output counters.
  struct output_sample {
    bool fg = false;
    // With depth: rendered as the colour frame (scene not placed or strength
    // blend zero), or still fading in.
    bool scene_flat = false, scene_fading = false;
    bool depth_ready = false, reused_depth = false;
    depth_gap gap = depth_gap::none;
  };
  // The pool work of the export rings: one being built, those being released.
  // Counted process-wide, so that a destroyed device waits for it
  // (publisher_t::device_destroyed).
  struct ring_jobs_t {
    std::mutex mutex;
    std::condition_variable idle;
    unsigned outstanding = 0;

    bool busy() {
      std::lock_guard<std::mutex> lock(mutex);
      return outstanding != 0;
    }

    void leave() {
      {
        std::lock_guard<std::mutex> lock(mutex);
        --outstanding;
      }
      idle.notify_all();
    }
  };
  inline ring_jobs_t &ring_jobs() {
    static auto *value = new ring_jobs_t;  // Deliberately leaked: a job may outlive the publisher.
    return *value;
  }
  inline void CALLBACK ring_job_task(PTP_CALLBACK_INSTANCE, void *context) {
    std::unique_ptr<std::function<void()>> job(static_cast<std::function<void()> *>(context));
    (*job)();
    job.reset();
    // Last: a waiter may then release the device.
    ring_jobs().leave();
  }
  // Runs work and destroys it, with what it owns, on a pool thread; here when
  // told to, or without a pool thread.
  inline void run_ring_job(bool here, std::function<void()> work) {
    auto job = std::make_unique<std::function<void()>>(std::move(work));
    if (!here) {
      {
        std::lock_guard<std::mutex> lock(ring_jobs().mutex);
        ++ring_jobs().outstanding;
      }
      if (sunshine_game3d::pool::submit(sunshine_game3d::pool::family::export_ring, ring_job_task, job.get())) {
        job.release();
        return;
      }
      ring_jobs().leave();
    }
    (*job)();
  }

  // Own native objects rather than ReShade wrappers, which disappear during runtime teardown.
  struct generation_t {
    api::device_api backend = api::device_api::d3d11;
    api::effect_runtime *runtime = nullptr;
    api::effect_runtime *owner_runtime = nullptr;
    bool owner_destroyed = false;
    std::uint64_t nonce = 0;
    std::uint64_t id = 0;
    std::uint64_t last_submitted = 0;
    std::uint64_t native_swapchain = 0;
    std::uint64_t pending_qpc = 0;
    float pending_ui_parallax_uv = 0.f;
    std::uint32_t pending_slot = wire::slot_count;
    bool signal_failed = false;
    bool pending_overlay = false;
    bool rendered_directly = false; // Logged once per generation.
    // Diagnostic disposition travels with this copy until its slot is actually
    // published. A later effects callback must not relabel an earlier copy.
    std::optional<output_sample> pending_output;
    // The open overlay's compositor (export_ring::prepare_overlay), its last
    // composition and when an export last found the overlay open.
    std::shared_ptr<sunshine::overlay::compositor_t> overlay;
    std::uint64_t composed_sequence = 0;
    std::chrono::steady_clock::time_point composed_at{};
    // A D3D12 command list does not retain the resource referenced by a recorded copy.
    // Hold the source across effect reload/destruction until submission is completed.
    std::array<com_ptr<IUnknown>, wire::slot_count> submitted_sources;
    source_t source;
    std::array<handle_t, wire::slot_count> texture_handles;
    handle_t fence_handle;
    std::array<com_ptr<ID3D11Texture2D>, wire::slot_count> textures11;
    com_ptr<ID3D11Device5> device11;
    com_ptr<ID3D11DeviceContext4> context11;
    com_ptr<ID3D11Fence> fence11;
    std::array<com_ptr<ID3D12Resource>, wire::slot_count> textures12;
    com_ptr<ID3D12Device> device12;
    com_ptr<ID3D12CommandQueue> queue12;
    com_ptr<ID3D12Fence> fence12;

#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
    // SunshineGame3DTestTeardownOrder: named by the publisher member that
    // held it last (export_ring::note_rings).
    ~generation_t() {
      sunshine_game3d::test::teardown::generation_destroyed(this);
    }

#endif
    std::uint64_t completed() const {
      return fence11 ? fence11->GetCompletedValue() : fence12 ? fence12->GetCompletedValue() :
                                                                0;
    }

    bool finished() const {
      const auto value = completed();
      return value == UINT64_MAX || (pending_slot == wire::slot_count && !signal_failed && value >= last_submitted);
    }

    api::resource texture(std::uint32_t index) const {
      return {reinterpret_cast<std::uint64_t>(backend == api::device_api::d3d11 ? static_cast<void *>(textures11[index].get()) : static_cast<void *>(textures12[index].get()))};
    }

    // Unloading an add-on cannot run a background reaper after its DLL is gone. Preserve only
    // outstanding native allocations until process exit rather than wait on the game's GPU.
    void preserve_inflight_on_unload() {
      if (finished()) {
        return;
      }
      for (auto &texture : textures11) {
        texture.release();
      }
      for (auto &texture : textures12) {
        texture.release();
      }
      fence11.release();
      fence12.release();
      for (auto &source : submitted_sources) source.release();
      if (overlay) new std::shared_ptr<sunshine::overlay::compositor_t>(std::move(overlay));
      log(reshade::log::level::warning, "Sunshine SBS: preserving one in-flight generation until process exit during add-on unload");
    }

    // Only the game's own thread may call a device made with
    // D3D11_CREATE_DEVICE_SINGLETHREADED: its ring is built and released there.
    bool single_threaded() const {
      return device11.get() && (device11->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) != 0;
    }

    // The interfaces of the game's device and queue, on its presenting thread.
    bool open_native(api::device_api renderer, std::uint64_t native_device_handle, std::uint64_t native_queue_handle) {
      backend = renderer;
      HRESULT hr = E_FAIL;
      if (backend == api::device_api::d3d11) {
        auto *native_device = reinterpret_cast<ID3D11Device *>(native_device_handle);
        auto *native_context = reinterpret_cast<ID3D11DeviceContext *>(native_queue_handle);
        if (FAILED(hr = native_device->QueryInterface(IID_PPV_ARGS(device11.put()))) || FAILED(hr = native_context->QueryInterface(IID_PPV_ARGS(context11.put())))) {
          log_hr("D3D11 shared fence interfaces", hr);
          return false;
        }
      } else if (backend == api::device_api::d3d12) {
        auto *native_device = reinterpret_cast<ID3D12Device *>(native_device_handle);
        auto *native_queue = reinterpret_cast<ID3D12CommandQueue *>(native_queue_handle);
        if (FAILED(hr = native_device->QueryInterface(IID_PPV_ARGS(device12.put()))) || FAILED(hr = native_queue->QueryInterface(IID_PPV_ARGS(queue12.put())))) {
          log_hr("D3D12 shared fence interfaces", hr);
          return false;
        }
      } else {
        return false;
      }
      return true;
    }

    // The shared fence and slots, on any thread that may call the device
    // (single_threaded). cancelled ends it before the next slot.
    bool allocate(const std::atomic<bool> *cancelled = nullptr) {
      HRESULT hr = E_FAIL;
      if (backend == api::device_api::d3d11) {
        if (FAILED(hr = device11->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(fence11.put()))) || FAILED(hr = fence11->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, fence_handle.put()))) {
          log_hr("D3D11 shared fence", hr);
          return false;
        }
        D3D11_TEXTURE2D_DESC desc {};
        desc.Width = source.width * 2;
        desc.Height = source.height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = source.format;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        // Modern D3D11 NT sharing with a shared fence. No keyed-mutex waits are involved.
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        for (std::uint32_t index = 0; index < wire::slot_count; ++index) {
          if (cancelled && cancelled->load(std::memory_order_relaxed)) return false;
          com_ptr<IDXGIResource1> shared;
          if (FAILED(hr = device11->CreateTexture2D(&desc, nullptr, textures11[index].put())) || FAILED(hr = textures11[index]->QueryInterface(IID_PPV_ARGS(shared.put()))) || FAILED(hr = shared->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, texture_handles[index].put()))) {
            log_hr("D3D11 shared texture", hr);
            return false;
          }
        }
      } else if (backend == api::device_api::d3d12) {
        if (FAILED(hr = device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(fence12.put()))) || FAILED(hr = device12->CreateSharedHandle(fence12.get(), nullptr, GENERIC_ALL, nullptr, fence_handle.put()))) {
          log_hr("D3D12 shared fence", hr);
          return false;
        }
        D3D12_HEAP_PROPERTIES heap {};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = source.width * 2;
        desc.Height = source.height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = source.format;
        desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
        for (std::uint32_t index = 0; index < wire::slot_count; ++index) {
          if (cancelled && cancelled->load(std::memory_order_relaxed)) return false;
          if (FAILED(hr = device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(textures12[index].put()))) || FAILED(hr = device12->CreateSharedHandle(textures12[index].get(), nullptr, GENERIC_ALL, nullptr, texture_handles[index].put()))) {
            log_hr("D3D12 shared texture", hr);
            return false;
          }
        }
      } else {
        return false;
      }
      return true;
    }

    // The native renderer writes this slot, or the overlay's stereo image for
    // it, directly on the same command list; its inputs are the renderer's own
    // resources, retained by its fence. Called before those commands: an
    // exception cannot make recorded work appear idle.
    void adopt_rendered(std::uint32_t index, std::uint64_t sequence) {
      submitted_sources[index].reset();
      last_submitted = sequence;
    }

    // Copies input to where this slot's picture goes: the slot itself, or the
    // overlay's stereo image (destination).
    void submit(api::command_list *commands, api::resource input, std::uint32_t index, std::uint64_t sequence,
        api::resource destination = {}) {
      auto &submitted_source = submitted_sources[index];
      submitted_source.reset();
      auto *source_object = reinterpret_cast<IUnknown *>(input.handle);
      source_object->AddRef();
      *submitted_source.put() = source_object;
      if (!destination.handle) destination = texture(index);
      // Set this before appending commands: an exception cannot make recorded work appear idle.
      last_submitted = sequence;
      commands->barrier(input, api::resource_usage::shader_resource, api::resource_usage::copy_source);
      if (backend == api::device_api::d3d12) {
        commands->barrier(destination, api::resource_usage::general, api::resource_usage::copy_dest);
      }
      commands->copy_resource(input, destination);
      if (backend == api::device_api::d3d12) {
        commands->barrier(destination, api::resource_usage::copy_dest, api::resource_usage::general);
      }
      commands->barrier(input, api::resource_usage::copy_source, api::resource_usage::shader_resource);
      // The native overlay is drawn after techniques. Its composition must be included in
      // this same bounded submission before signalling or exposing the slot to Sunshine.
    }
  };

  // The next ring while a pool job builds it (export_ring::serve). The last of
  // its two holders, the job and the publisher, releases an unwanted one.
  struct ring_build_t {
    api::effect_runtime *runtime = nullptr;
    api::device *device = nullptr;
    source_t source;
    // When a Present last asked for it (export_ring::release_idle_rings).
    std::chrono::steady_clock::time_point asked{};
    std::atomic<bool> cancelled{false}, done{false};
    // The job's until done.
    std::unique_ptr<generation_t> ring;  // Null after a failure.
    DWORD thread = 0;
    double ms = 0;
  };

  // The export ring, the producer side of the wire: it owns the shared state's view, the
  // published metadata, the active and retired generations and the one being built, their slots
  // and the ring counters.
  //
  // publisher_t holds it as ring_, at the former position of the active generation, and calls
  // it only under publisher_t's mutex_. It has no user-declared destructor: the unload steps
  // run from publisher_t's destructor (unload, unmap), and its generations are destroyed with
  // ring_ (retired, then active), after parked_ and before overlays_, as before.
  // What it needs of the publisher comes as callables: release_views(texture) drops the views
  // renderers cached of a released ring's slot, and count_output(runtime, sample, now) adds a
  // published slot's sample to its runtime's SBS output counters.
  class export_ring {
    friend class publisher_t;
#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
    friend struct publisher_tests;
#endif

  public:
    // Add-on unload (publisher_t's destructor, unless the process is
    // stopping): hosts see the identity alone, and each generation with
    // unfinished GPU work keeps its native allocations until process exit.
    void unload() {
#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
      namespace teardown = sunshine_game3d::test::teardown;
#endif
      if (shared_) {
        publish(identity_);
        tell(wire::own_stereo_e::no_picture);
#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
        teardown::note(teardown::step::identity_published);
#endif
      }
      if (generation_) {
        generation_->preserve_inflight_on_unload();
#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
        teardown::note(teardown::step::preserved, teardown::ring_owner::active);
#endif
      }
      if (retired_) {
        retired_->preserve_inflight_on_unload();
#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
        teardown::note(teardown::step::preserved, teardown::ring_owner::retired);
#endif
      }
    }

    // The shared state's view ends with the publisher (its destructor); the
    // mapping is the publisher's.
    void unmap() {
      if (shared_) {
        UnmapViewOfFile(shared_);
#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
        namespace teardown = sunshine_game3d::test::teardown;
        teardown::note(teardown::step::unmapped);
#endif
      }
    }

    // The ring part of frame(): gives the consumer `nonce` this runtime's ring
    // for `source`. The current generation serves while it matches; otherwise
    // it ends (ring_replaced), a pool job builds the next one, and the Present
    // that finds that ready publishes its metadata and handles. False: this
    // Present exports nothing.
    template<class Views>
    bool serve(api::effect_runtime *runtime, const source_t &source, std::uint64_t nonce, api::device_api backend,
        std::uint64_t native_device, std::uint64_t native_queue, const Views &release_views) {
      const bool replace = !generation_ || generation_->runtime != runtime || generation_->nonce != nonce ||
                           !same_ring(generation_->source, source);
      if (replace) {
        if (generation_) {
          deactivate(generation_->runtime, "ring_replaced");
        }
        retire_destroyed_generation(release_views);
        if (generation_ && !generation_->finished()) {
          return false;
        }
        release_ring(generation_, release_views);
        const auto now = std::chrono::steady_clock::now();
        if (now < retry_at_) {
          return false;
        }
        if (next_generation_ >= wire::max_generation) {
          deactivate(runtime, "generation_limit");
          return false;
        }
        if (build_ && (build_->runtime != runtime || !same_ring(build_->source, source))) cancel_build();
        if (!build_) {
          // An outgoing ring frees its memory before the next one takes its own.
          if (ring_jobs().busy()) return false;
          start_build(runtime, source, backend, native_device, native_queue);
        }
        build_->asked = now;
        if (!build_->done.load(std::memory_order_acquire)) return false;
        const auto built = std::move(build_);
        if (!built->ring) {
          deactivate(runtime, "ring_creation_failed");
          retry_at_ = now + std::chrono::seconds(2);
          return false;
        }
        generation_ = std::move(built->ring);
        generation_->runtime = generation_->owner_runtime = runtime;
        generation_->native_swapchain = runtime->get_native();
        generation_->nonce = nonce;
        generation_->id = ++next_generation_;
        wire::metadata_t metadata = identity_;
        set_source(metadata, source);
        metadata.generation = generation_->id;
        metadata.accepted_consumer_nonce = nonce;
        for (std::uint32_t index = 0; index < wire::slot_count; ++index) {
          metadata.texture_handles[index] = reinterpret_cast<std::uint64_t>(generation_->texture_handles[index].get());
        }
        metadata.ready_fence_handle = reinterpret_cast<std::uint64_t>(generation_->fence_handle.get());
        publish(metadata, true, runtime);
        char message[256];
        std::snprintf(message, sizeof(message),
          "Sunshine SBS: generation %llu, %ux%u full SBS, DXGI %u, D3D%u, %s, protocol %u (source color %u), built %s the present thread in %.1f ms",
          static_cast<unsigned long long>(metadata.generation),
          metadata.packed_width,
          metadata.packed_height,
          metadata.dxgi_format,
          backend == api::device_api::d3d11 ? 11u : 12u,
          metadata.color_transfer == wire::transfer::scrgb ? "scRGB" :
          metadata.color_transfer == wire::transfer::pq ? "PQ HDR10" :
          "sRGB",
          metadata.protocol_version,
          static_cast<unsigned>(source.color.input),
          built->thread == GetCurrentThreadId() ? "on" : "off", built->ms);
        log(reshade::log::level::info, message);
      }
      return true;
    }

    // Builds runtime's next ring for source in a pool job; a device that only
    // this thread may call builds it here (done on return).
    void start_build(api::effect_runtime *runtime, const source_t &source, api::device_api backend,
        std::uint64_t native_device, std::uint64_t native_queue) {
      build_ = std::make_shared<ring_build_t>();
      build_->runtime = runtime;
      build_->device = runtime->get_device();
      build_->source = source;
      build_->ring = std::make_unique<generation_t>();
      build_->ring->source = source;
      const bool opened = build_->ring->open_native(backend, native_device, native_queue);
      run_ring_job(!opened || build_->ring->single_threaded(), [build = build_, opened] {
        const sunshine_game3d::stopwatch watch;
        if (!opened || !build->ring->allocate(&build->cancelled)) build->ring.reset();
        build->thread = GetCurrentThreadId();
        build->ms = watch.ms();
        build->done.store(true, std::memory_order_release);
      });
    }

    // Drops the ring being built (runtime's, or any): its job ends before the
    // next slot, and what it built is released on a pool thread.
    void cancel_build(api::effect_runtime *runtime = nullptr) {
      if (!build_ || (runtime && build_->runtime != runtime)) return;
      build_->cancelled.store(true, std::memory_order_relaxed);
      run_ring_job(false, [build = std::move(build_)] {});
    }

    // Only a consumer that declared this export protocol is answered
    // (docs/reshade-sbs.md, GPU handoff contract): a host of another release
    // is refused by name, once per request, and gets no ring. Zero is a
    // request that declared nothing, or one being replaced (its successor's
    // declaration was read).
    bool consumer_speaks_protocol(api::effect_runtime *runtime, std::uint64_t nonce) {
      const auto protocol = read_consumer_protocol(*shared_, nonce);
      if (protocol == wire::version) return true;
      if (protocol && refused_nonce_ != nonce) {
        refused_nonce_ = nonce;
        char message[256];
        std::snprintf(message, sizeof(message), "Sunshine SBS: refusing a host that speaks export protocol %u; this add-on speaks protocol %u (%u export slots). Install the Sunshine 3D host and add-on of the same release; no stereo export to this host.", protocol, wire::version, wire::slot_count);
        log(reshade::log::level::warning, message);
      }
      deactivate(runtime, protocol ? "consumer_protocol" : "consumer_undeclared");
      return false;
    }

    // Claims a slot for this Present's export (docs/reshade-sbs.md, GPU handoff
    // contract): a free slot first, else the oldest ready slot that a newer
    // completed frame supersedes. The consumer claims the newest ready frame
    // whose fence passed, so the newest completed frame of the ready and
    // reading slots is the one it claims next (or holds) and is never written
    // over, even while a newer write is still queued: a consumer that comes
    // late still finds it, instead of nothing until the queued write lands. A
    // slot is reusable once its previous GPU write completed: a ready slot
    // whose write is still queued is never reused either. A free slot also
    // waits for its write: the producer can release an unpublished copy
    // before its fence passes.
    // overwrote: a ready slot was claimed.
    std::uint32_t acquire_slot(std::uint64_t completed, bool *overwrote = nullptr) {
      if (overwrote) *overwrote = false;
      // A recorded copy must be fenced before admitting the next. Submitted
      // work is bounded by the existing ring, not a global one-copy gate.
      if (!generation_ || generation_->signal_failed || completed == UINT64_MAX ||
          generation_->pending_slot != wire::slot_count) return wire::slot_count;
      const auto id = generation_->id;
      std::array<wire::slot_state, wire::slot_count> states{};
      std::array<bool, wire::slot_count> current{};
      std::uint64_t newest_completed = 0;
      for (std::uint32_t index = 0; index < wire::slot_count; ++index) {
        const auto control = static_cast<std::uint64_t>(InterlockedCompareExchange64(
          reinterpret_cast<volatile LONG64 *>(&shared_->slots[index].control), 0, 0));
        current[index] = wire::control_generation(control) == id;
        states[index] = wire::control_state(control);
        if (current[index] && (states[index] == wire::slot_state::ready || states[index] == wire::slot_state::reading) &&
            shared_->slots[index].sequence <= completed)
          newest_completed = std::max(newest_completed, shared_->slots[index].sequence);
      }
      const auto written = [&](std::uint32_t index) {
        return current[index] && completed >= shared_->slots[index].sequence;
      };
      for (std::uint32_t offset = 0; offset < wire::slot_count; ++offset) {
        const auto index = (next_slot_ + offset) % wire::slot_count;
        if (states[index] == wire::slot_state::free && written(index) &&
            exchange_state(shared_->slots[index], id, wire::slot_state::writing, wire::slot_state::free)) return index;
      }
      // Completed ready slots oldest first; a claim the consumer won meanwhile moves on.
      std::array<std::uint32_t, wire::slot_count> order{};
      for (std::uint32_t index = 0; index < wire::slot_count; ++index) order[index] = index;
      std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
        return shared_->slots[a].sequence < shared_->slots[b].sequence;
      });
      for (const auto index : order) {
        if (states[index] != wire::slot_state::ready || !written(index) || shared_->slots[index].sequence >= newest_completed) continue;
        if (exchange_state(shared_->slots[index], id, wire::slot_state::writing, wire::slot_state::ready)) {
          if (overwrote) *overwrote = true;
          return index;
        }
      }
      return wire::slot_count;
    }

    // Called once after each acquire_slot. Only a previously published slot
    // acquired from free proves a consumer returned it. Consume the publication
    // on either kind of acquisition, even if this write is later abandoned.
    bool consumer_silent(std::uint32_t index, bool overwrote, std::uint64_t now) {
      bool returned = false;
      if (index < wire::slot_count) {
        returned = published_slots_[index] && !overwrote;
        published_slots_[index] = false;
      }
      // A pause in the game's own Presents is not the consumer's silence.
      const bool paused = now < silent_seen_ || now - silent_seen_ > 1000;
      silent_seen_ = now;
      if (returned || paused || !generation_ || generation_->id != silent_generation_) {
        silent_generation_ = generation_ ? generation_->id : 0;
        silent_since_ = now;
        return false;
      }
      return now - silent_since_ >= consumer_silence_ms;
    }

    // Clears the active generation's request when it is still the current one.
    void withdraw_request() {
      if (generation_)
        InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&shared_->consumer_nonce), 0, static_cast<LONG64>(generation_->nonce));
    }

    template<class Views>
    void retire_destroyed_generation(const Views &release_views) {
      if (retired_ && retired_->finished()) {
        release_ring(retired_, release_views);
      }
      if (!generation_ || !generation_->owner_destroyed) {
        return;
      }
      if (generation_->finished()) {
        release_ring(generation_, release_views);
        return;
      }
      if (!retired_) {
        retired_ = std::move(generation_);
        log(reshade::log::level::warning, "Sunshine SBS: retaining a destroyed runtime's pending generation; successor runtime may export");
      } else if (!retirement_limit_logged_) {
        retirement_limit_logged_ = true;
        log(reshade::log::level::error, "Sunshine SBS: two runtime generations have unconfirmed GPU work; restart the game to resume export");
      }
    }

    // One-shot invalidation also covers identity metadata published before a host connects.
    // The reason is logged once, when the export actually stops; only then
    // does this return true.
    bool deactivate(api::effect_runtime *runtime, const char *reason = "stopped") {
      if (!runtime) {
        return false;
      }
      const bool stopped = published_runtime_ == runtime;
      if (stopped) {
        publish(identity_);
        char message[160];
        std::snprintf(message, sizeof(message), "Sunshine SBS: export inactive (%s, %s); waiting for a valid focused technique", reason,
          export_pause_class(reason));
        log(reshade::log::level::info, message);
      }
      if (generation_ && generation_->runtime == runtime) {
        if (generation_->overlay) generation_->overlay->cancel();
        generation_->runtime = nullptr;
      }
      return stopped;
    }

    // Arms the overlay's composition for the export into slot index
    // (pending_overlay). The first export that finds the overlay open has a
    // pool job make its compositor; until that is ready the picture goes out
    // without the controls. False: the overlay cannot be composed.
    bool prepare_overlay(api::effect_runtime *runtime, api::resource_view native_rtv, std::uint32_t index) {
      auto &g = *generation_;
      g.composed_at = std::chrono::steady_clock::now();
      if (!g.overlay) {
        auto *device = runtime->get_device();
        if (!build_overlay(static_cast<DXGI_FORMAT>(device->get_resource_desc(device->get_resource_from_view(native_rtv)).texture.format)))
          return false;
      }
      if (!g.overlay->ready()) return !g.overlay->failed();
      return g.pending_overlay = g.overlay->prepare(runtime, native_rtv, g.texture(index));
    }

    bool build_overlay(DXGI_FORMAT native_format) {
      auto &g = *generation_;
      const bool d3d11 = g.backend == api::device_api::d3d11;
      g.overlay = std::make_shared<sunshine::overlay::compositor_t>();
      if (!g.overlay->open(g.backend, d3d11 ? static_cast<IUnknown *>(g.device11.get()) : g.device12.get(), g.context11.get(),
          g.source.width, g.source.height, native_format, g.source.format, g.source.color.input, export_space(g.source.color.output)))
        return false;
      run_ring_job(g.single_threaded(), [overlay = g.overlay, present = GetCurrentThreadId()] {
        const sunshine_game3d::stopwatch watch;
        overlay->create();
        if (!overlay->ready()) return;
        char message[128];
        std::snprintf(message, sizeof(message), "Sunshine SBS: stereo overlay built %s the present thread in %.1f ms",
          GetCurrentThreadId() == present ? "on" : "off", watch.ms());
        log(reshade::log::level::info, message);
      });
      return true;
    }

    // Publishes the pending export, then queues its fence signal behind the
    // pack and overlay already submitted on the generation's queue (D3D11
    // flushes after it). Ready first: the consumer claims a slot only once the
    // fence reached its sequence, so a ready slot is never read early and
    // every fence wake finds its slot ready. A recording retired by reload,
    // focus or nonce changes, or whose overlay composite was never recorded,
    // is still fenced but never published; its slot is freed for a later
    // Present, behind that fence. A failed signal withdraws the slot
    // and deactivates the export (runtime: the reshade_present caller, null
    // from finish_present).
    template<class Counts>
    void signal_pending(api::effect_runtime *runtime, const Counts &count_output) {
      auto &g = *generation_;
      const auto index = std::exchange(g.pending_slot, wire::slot_count);
      const bool composed = !std::exchange(g.pending_overlay, false);
      if (!composed && g.overlay) g.overlay->cancel();
      const bool publish = composed && g.runtime && published_runtime_ == g.runtime && read_nonce(*shared_) == g.nonce;
      if (publish) complete_slot(index, g.pending_qpc, count_output);
      else if (g.runtime) {
        // An unpublished slot of an active ring returns to it (a deactivated
        // ring's slots are never used again): left `writing`, no later
        // Present could take it (acquire_slot takes free and ready slots), and
        // four such Presents would stop the generation's exports. Its sequence
        // makes the next writer wait for the work already recorded into it.
        shared_->slots[index].sequence = g.last_submitted;
        exchange_state(shared_->slots[index], g.id, wire::slot_state::free, wire::slot_state::writing);
      }
      HRESULT hr = E_FAIL;
      if (g.backend == api::device_api::d3d11) {
        hr = g.context11->Signal(g.fence11.get(), g.last_submitted);
        g.context11->Flush();
      } else {
        // The add-on's own fence (signal_own): never a game Signal to the
        // order hooks.
        hr = sunshine_streamline::native_observer::signal_own(g.queue12.get(), g.fence12.get(), g.last_submitted);
      }
      if (SUCCEEDED(hr)) return;
      g.signal_failed = true;
      if (publish) exchange_state(shared_->slots[index], g.id, wire::slot_state::writing, wire::slot_state::ready);
      log_hr(g.backend == api::device_api::d3d11 ? "D3D11 publication fence signal" : "D3D12 publication fence signal", hr);
      deactivate(runtime ? runtime : g.runtime, "fence_signal_failed");
    }

    // At the end of each Present. A ring that stopped exporting (deactivated:
    // focus loss, no consumer; retired with its runtime) goes once the GPU
    // finished with it, which frees its four 2W x H slots (265-530 MB at 4K).
    // A ring being built goes once no Present asked for it for missed_hold.
    // An exporting ring gives up the compositor of an overlay closed for
    // overlay_idle, with its two images (133-199 MB at 4K), once the GPU passed
    // its last composition; an overlay opened again has it built again.
    template<class Views>
    void release_idle_rings(const Views &release_views) {
      if (generation_ && !generation_->runtime && generation_->finished()) release_ring(generation_, release_views);
      if (retired_ && retired_->finished()) release_ring(retired_, release_views);
      const bool composed = generation_ && generation_->overlay;
      if (!composed && !build_) return;
      const auto now = std::chrono::steady_clock::now();
      if (composed && now - generation_->composed_at >= overlay_idle && generation_->completed() >= generation_->composed_sequence) {
        if (const auto scene = generation_->overlay->scene(); scene.handle) release_views(scene);
        run_ring_job(generation_->single_threaded(), [released = std::move(generation_->overlay)] {});
      }
      if (build_ && now - build_->asked >= missed_hold) cancel_build();
    }

    // Releases a finished ring on a pool thread: its last references free the
    // slots' memory in the driver, milliseconds of a Present. Renderers cache
    // render-target views of the textures they pack into (renderer::pack), the
    // slots and the overlay's stereo image, and drop them only at their next
    // pack; a D3D11 view holds its texture, so they are dropped here first or
    // that VRAM would stay allocated.
    template<class Views>
    void release_ring(std::unique_ptr<generation_t> &ring, const Views &release_views) {
      if (!ring) return;
      for (std::uint32_t index = 0; index < wire::slot_count; ++index) {
        const auto texture = ring->texture(index);
        if (!texture.handle) continue;
        release_views(texture);
      }
      if (ring->overlay)
        if (const auto scene = ring->overlay->scene(); scene.handle) release_views(scene);
#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
      note_rings();
#endif
      const bool here = ring->single_threaded();
      run_ring_job(here, [released = std::shared_ptr<generation_t>(std::move(ring))] {});
    }

#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
    // SunshineGame3DTestTeardownOrder: the member that holds each ring now,
    // which names the ring when it is destroyed.
    void note_rings() const {
      sunshine_game3d::test::teardown::note_rings(generation_.get(), retired_.get());
    }
#endif

    template<class Counts>
    void complete_slot(std::uint32_t index, std::uint64_t qpc, const Counts &count_output) {
      const auto now = sunshine_game3d::clock::game_now();
      auto &slot = shared_->slots[index];
      slot.sequence = generation_->last_submitted;
      slot.qpc = qpc;
      slot.cursor_plane_flags = wire::cursor_plane_present;
      slot.ui_parallax_uv = generation_->pending_ui_parallax_uv;
      published_slots_[index] = true;
      store_state(slot, generation_->id, wire::slot_state::ready);
      if (const auto sample = std::exchange(generation_->pending_output, std::nullopt))
        count_output(generation_->runtime, *sample, now);
    }

    void publish(const wire::metadata_t &metadata, bool reset_slots = false, api::effect_runtime *owner = nullptr) {
      InterlockedIncrement(reinterpret_cast<volatile LONG *>(&shared_->metadata_sequence));
      published_metadata_ = metadata;
      published_runtime_ = owner;
      MemoryBarrier();
      shared_->metadata = metadata;
      if (reset_slots) {
        published_slots_.fill(false);
        for (auto &slot : shared_->slots) {
          slot.sequence = 0;
          slot.qpc = 0;
          slot.cursor_plane_flags = 0;
          slot.ui_parallax_uv = 0.f;
          store_state(slot, metadata.generation, wire::slot_state::free);
        }
      }
      MemoryBarrier();
      InterlockedIncrement(reinterpret_cast<volatile LONG *>(&shared_->metadata_sequence));
    }

    // What the host reads about the game's own 3D, and telling it another.
    wire::own_stereo_e own_stereo() const { return wire::own_stereo_from(shared_->own_stereo); }
    void tell(wire::own_stereo_e word) {
      InterlockedExchange(reinterpret_cast<volatile LONG *>(&shared_->own_stereo), static_cast<LONG>(word));
    }

    static void set_source(wire::metadata_t &metadata, const source_t &source) {
      metadata.window = reinterpret_cast<std::uint64_t>(source.window);
      metadata.adapter_luid = source.adapter;
      metadata.source_width = source.width;
      metadata.source_height = source.height;
      metadata.packed_width = source.width * 2;
      metadata.packed_height = source.height;
      metadata.dxgi_format = static_cast<std::uint32_t>(source.format);
      metadata.color_transfer = source.color.output;
      metadata.protocol_version = wire::version;
    }

  private:
    wire::shared_state_t *shared_ = nullptr;
    wire::metadata_t identity_;
    wire::metadata_t published_metadata_;
    api::effect_runtime *published_runtime_ = nullptr;
    std::unique_ptr<generation_t> generation_;
    // A missing finish_present after runtime destruction must not wedge the next runtime.
    // Bound this fallback to one retired ring plus the active ring; never allocate indefinitely.
    std::unique_ptr<generation_t> retired_;
    // The next ring, from the Present that needs it until one adopts it.
    std::shared_ptr<ring_build_t> build_;
    // How long no Present may ask for a ring being built before it goes.
    static constexpr auto missed_hold = std::chrono::milliseconds(250);
    static constexpr auto overlay_idle = std::chrono::seconds(10);
    bool retirement_limit_logged_ = false;
    std::uint64_t next_generation_ = 0;
    std::uint32_t next_slot_ = 0;
    // Producer-local publication history for the current shared slots.
    std::array<bool, wire::slot_count> published_slots_{};
    // consumer_silent: the generation watched and when its consumer last
    // returned a slot. Well above a host's longest pause between conversions
    // of a presenting game.
    std::uint64_t silent_generation_ = 0;
    std::uint64_t silent_since_ = 0, silent_seen_ = 0;
    static constexpr std::uint64_t consumer_silence_ms = 5000;
    // The last request refused for another export protocol, named once.
    std::uint64_t refused_nonce_ = 0;
    std::chrono::steady_clock::time_point retry_at_ {};
  };
}  // namespace sunshine_exporter
