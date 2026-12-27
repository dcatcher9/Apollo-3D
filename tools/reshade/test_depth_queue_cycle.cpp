// SPDX-License-Identifier: GPL-3.0-only
// Opt-in GPU regression using the production capture owner and native observer.
// This models a legal game queue dependency, not an already-deadlocked game:
// producer waits for a fence the consumer will signal after its current effects
// callback. Only the add-on's reverse Wait can turn that ordering into a cycle.
// Every path releases the game's fence from the CPU before bounded GPU cleanup.
#include "streamline_depth_capture.h"
#include "streamline_native_observer.h"

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

// ReShade's header-only logging API locates these exports. No ReShade is loaded
// here, and the capture owner reports each step that took long on this machine.
extern "C" __declspec(dllexport) bool ReShadeRegisterAddon(void *, std::uint32_t) { return false; }
extern "C" __declspec(dllexport) void ReShadeUnregisterAddon(void *) {}
extern "C" __declspec(dllexport) void ReShadeLogMessage(void *, int, const char *message) {
  std::fprintf(stderr, "%s\n", message ? message : "");
}

namespace {
  namespace capture = sunshine_streamline::depth_capture;
  namespace observer = sunshine_streamline::native_observer;
  template<class T> struct com_ptr {
    T *value{};
    ~com_ptr() { if (value) value->Release(); }
    T *operator->() const { return value; }
    T **put() { return &value; }
    std::uint64_t native() const { return reinterpret_cast<std::uint64_t>(value); }
  };
  // ReShade reports every game list's lifecycle from its proxy, in this order
  // around the native calls; these stand in for it.
  using list_event = capture::list_event;
  HRESULT reset_list(com_ptr<ID3D12GraphicsCommandList> &list, ID3D12CommandAllocator *allocator, ID3D12PipelineState *state) {
    const auto result = list->Reset(allocator, state);
    if (SUCCEEDED(result)) capture::observe_list_event(list.native(), list_event::reset);
    return result;
  }
  HRESULT close_list(com_ptr<ID3D12GraphicsCommandList> &list) {
    capture::observe_list_event(list.native(), list_event::closed);
    return list->Close();
  }
  void require(bool okay, const char *message) {
    if (!okay) throw std::runtime_error(message);
  }
  void checked(HRESULT value, const char *message) {
    if (FAILED(value)) {
      char text[256]{};
      std::snprintf(text, sizeof(text), "%s: HRESULT=0x%08lx", message, static_cast<unsigned long>(value));
      throw std::runtime_error(text);
    }
  }
  // The capture owner's depth_choice for an acquisition (docs/reshade-sbs.md,
  // Frame record) repeats what that acquisition returned, and names the role
  // of its source: fg_depth under a required FG scope, else scene_depth
  // whenever it reported a source (none without one).
  void require_choice(std::uint64_t queue, std::uint64_t present, bool acquired, const capture::packet &packet,
      const capture::capture_diagnostic &diagnostic, bool frame_generation) {
    capture::depth_choice choice;
    require(capture::choice(queue, choice), "The capture owner kept no depth choice for its acquisition");
    const auto rung = frame_generation ? sunshine_game3d::source_slot::fg_depth :
      diagnostic.capture_id || diagnostic.sequence ? sunshine_game3d::source_slot::scene_depth :
      sunshine_game3d::source_slot::none;
    if (!(choice.present == present && choice.tick_ms == diagnostic.selection_tick_ms &&
        choice.decision.source_selected == acquired && choice.pixel_ready == packet.pixel_ready &&
        choice.result == diagnostic.result && choice.selection == diagnostic.selection &&
        choice.failure == diagnostic.failure && choice.decision.provider == diagnostic.provider &&
        choice.decision.epoch == diagnostic.epoch && choice.decision.sequence == diagnostic.sequence &&
        choice.decision.source_id == diagnostic.source_id && choice.decision.viewport == diagnostic.viewport &&
        choice.decision.capture_id == diagnostic.capture_id && choice.decision.pending_frame == diagnostic.pending_frame &&
        choice.decision.repeated_frame == diagnostic.repeated_frame && choice.rung == rung)) {
      std::printf("choice: present=%llu/%llu selected=%d/%d ready=%d/%d status=%s/%s selection=%s/%s capture=%llu/%llu "
        "sequence=%llu/%llu rung=%s/%s\n", static_cast<unsigned long long>(choice.present),
        static_cast<unsigned long long>(present), int(choice.decision.source_selected), int(acquired),
        int(choice.pixel_ready), int(packet.pixel_ready), capture::name(choice.result), capture::name(diagnostic.result),
        capture::name(choice.selection), capture::name(diagnostic.selection),
        static_cast<unsigned long long>(choice.decision.capture_id), static_cast<unsigned long long>(diagnostic.capture_id),
        static_cast<unsigned long long>(choice.decision.sequence), static_cast<unsigned long long>(diagnostic.sequence),
        sunshine_game3d::name(choice.rung), sunshine_game3d::name(rung));
      throw std::runtime_error("The capture owner's depth choice differs from the acquisition it returned");
    }
    if (acquired)
      require(choice.owner_established && choice.owner == packet.metadata.provider &&
        choice.owner_source == packet.metadata.source_id, "A selected source did not own its queue in the depth choice");
  }
  bool wait_until(ID3D12Fence *fence, UINT64 value, DWORD milliseconds) {
    const auto start = GetTickCount64();
    do {
      const auto completed = fence->GetCompletedValue();
      if (completed == UINT64_MAX) throw std::runtime_error("D3D12 device was removed");
      if (completed >= value) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (GetTickCount64() - start < milliseconds);
    return false;
  }

  struct fixture {
    com_ptr<ID3D12Device> device;
    com_ptr<ID3D12CommandQueue> producer, consumer;
    com_ptr<ID3D12Fence> game_gate, producer_done, consumer_done;
    com_ptr<ID3D12CommandAllocator> producer_allocator, producer_next_allocator, consumer_allocator;
    com_ptr<ID3D12GraphicsCommandList> producer_commands, consumer_commands;
    com_ptr<ID3D12Resource> source, destination;
    UINT64 rescue_gate_value{1};
    bool capture_initialized{}, drained{};

    fixture(unsigned width = 64, unsigned height = 64, bool packed = false) {
      checked(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device,
        reinterpret_cast<void **>(device.put())), "Create hardware D3D12 device");
      D3D12_COMMAND_QUEUE_DESC queue{};
      queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
      checked(device->CreateCommandQueue(&queue, IID_ID3D12CommandQueue,
        reinterpret_cast<void **>(producer.put())), "Create producer queue");
      checked(device->CreateCommandQueue(&queue, IID_ID3D12CommandQueue,
        reinterpret_cast<void **>(consumer.put())), "Create consumer queue");
      checked(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_ID3D12Fence,
        reinterpret_cast<void **>(game_gate.put())), "Create game ordering fence");
      checked(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_ID3D12Fence,
        reinterpret_cast<void **>(producer_done.put())), "Create producer completion fence");
      checked(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_ID3D12Fence,
        reinterpret_cast<void **>(consumer_done.put())), "Create consumer completion fence");
      for (auto *allocator : {&producer_allocator, &producer_next_allocator, &consumer_allocator})
        checked(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_ID3D12CommandAllocator,
          reinterpret_cast<void **>(allocator->put())), "Create command allocator");
      checked(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, producer_allocator.value,
        nullptr, IID_ID3D12GraphicsCommandList, reinterpret_cast<void **>(producer_commands.put())), "Create producer recording");
      checked(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, consumer_allocator.value,
        nullptr, IID_ID3D12GraphicsCommandList, reinterpret_cast<void **>(consumer_commands.put())), "Create consumer recording");
      D3D12_HEAP_PROPERTIES heap{};
      heap.Type = D3D12_HEAP_TYPE_DEFAULT;
      D3D12_RESOURCE_DESC texture{};
      texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      texture.Width = width;
      texture.Height = height;
      texture.DepthOrArraySize = texture.MipLevels = texture.SampleDesc.Count = 1;
      texture.Format = packed ? DXGI_FORMAT_R32G8X24_TYPELESS : DXGI_FORMAT_R32_FLOAT;
      texture.Flags = packed ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_NONE;
      texture.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
      checked(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
        packed ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_COPY_SOURCE, nullptr, IID_ID3D12Resource,
        reinterpret_cast<void **>(source.put())), "Create source depth texture");
      checked(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
        packed ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_ID3D12Resource,
        reinterpret_cast<void **>(destination.put())), "Create consumer depth texture");
      capture::initialize(true);
      capture::want_depth();
      capture_initialized = true;
      capture::observe_queue(producer.native());
      capture::observe_queue(consumer.native());
      capture::observe_list_event(producer_commands.native(), list_event::created);
      capture::observe_list_event(consumer_commands.native(), list_event::created);
      capture::observe_command(producer_commands.native());
      capture::observe_command(consumer_commands.native());
      capture::poll();
      require(observer::queue_ready(producer.native()) && observer::queue_ready(consumer.native()) &&
        observer::states_ready(producer_commands.native()) && observer::states_ready(consumer_commands.native()),
        "Production native observer did not establish complete queue/command coverage");
      // Installing coverage invalidates pre-install recordings. Begin fresh,
      // fully observed recordings exactly as a game does at its next Reset.
      checked(close_list(producer_commands), "Close pre-observer producer recording");
      checked(close_list(consumer_commands), "Close pre-observer consumer recording");
      checked(reset_list(producer_commands, producer_allocator.value, nullptr), "Start observed producer recording");
      checked(reset_list(consumer_commands, consumer_allocator.value, nullptr), "Start observed consumer recording");
    }

    void drain() {
      if (drained) return;
      // Signal on the CPU, never by queuing more work behind the suspect cycle.
      checked(game_gate->Signal(rescue_gate_value), "Release game fence from CPU for cleanup");
      checked(producer->Signal(producer_done.value, 100), "Fence producer cleanup");
      checked(consumer->Signal(consumer_done.value, 100), "Fence consumer cleanup");
      require(wait_until(producer_done.value, 100, 5000) && wait_until(consumer_done.value, 100, 5000),
        "GPU cleanup did not finish within its bounded deadline");
      drained = true;
    }

    ~fixture() {
      try { drain(); }
      catch (const std::exception &error) {
        std::fprintf(stderr, "FATAL bounded cleanup: %s\n", error.what());
        std::fflush(stderr);
        // Do not enter potentially blocking driver destruction after cleanup
        // failed. This is this fixture process only, never an attached game.
        std::_Exit(2);
      }
      if (capture_initialized) {
        // Production shutdown intentionally preserves queue owners whose GPU
        // work may still be live. This fixture has proved completion above;
        // report command/queue destruction just as the game integration does,
        // or sequential cases consume the owner's bounded four-queue registry.
        capture::command_destroyed(producer_commands.native());
        capture::command_destroyed(consumer_commands.native());
        capture::retire_queue(producer.native());
        capture::retire_queue(consumer.native());
        capture::poll();
        capture::shutdown();
      }
    }
  };

  void run(bool expect_cycle) {
    fixture gpu;
    capture::input input;
    input.epoch = input.sequence = 1;
    input.tick = GetTickCount64();
    input.viewport = 1;
    input.resource = {gpu.source.native(), 64, 64, {0, 0, 64, 64}};
    input.native_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    input.proof = sunshine_scene_depth::state_proof::declared;
    input.valid_until = sunshine_scene_depth::lifetime::until_present;
    input.source = capture::retain_source(gpu.source.native());
    input.source_present_generation = capture::source_present_generation(input.source);
    input.force_snapshot = true;
    require(bool(input.source), "Production owner failed to retain source identity");

    // The application has submitted independent producer work gated on a later
    // consumer signal. This is acyclic before the add-on intervenes.
    checked(gpu.producer->Wait(gpu.game_gate.value, 1), "Queue game producer dependency");
    capture::record_diagnostic recorded;
    const auto ticket = capture::nominate_evaluation(gpu.producer_commands.native(), input, UINT64_MAX, &recorded);
    std::printf("record: ticket=%llu status=%s stage=%s\n", static_cast<unsigned long long>(ticket),
      capture::name(recorded.result), capture::name(recorded.stage));
    require(ticket && recorded.result == capture::status::recorded, "Production capture rejected the legal producer copy");
    capture::finish(ticket, true);
    checked(close_list(gpu.producer_commands), "Close producer copy recording");
    ID3D12CommandList *producer_lists[]{gpu.producer_commands.value};
    gpu.producer->ExecuteCommandLists(1, producer_lists);
    // Resetting the list onto a DIFFERENT allocator is legal while the previous
    // submission runs; that previous allocator is kept alive and never reset.
    checked(reset_list(gpu.producer_commands, gpu.producer_next_allocator.value, nullptr),
      "Retire producer recording without resetting its in-flight allocator");

    // Earlier consumer work is empty/already submitted. This meets the provider's
    // flush-before-Wait contract, without a synthetic unsubmitted command list.
    capture::packet packet;
    capture::capture_diagnostic acquired;
    const bool metadata = capture::acquire(gpu.consumer.native(), 1, packet, &acquired);
    require_choice(gpu.consumer.native(), 1, metadata, packet, acquired, false);
    require(acquired.source_tick_ms == input.tick && acquired.selection_tick_ms >= input.tick &&
      acquired.newest_view_tick_ms >= input.tick && acquired.newest_view_tick_ms <= acquired.selection_tick_ms &&
      acquired.active_view_count == 1,
      "Acquisition diagnostics lost the source/view age at the actual selection boundary");
    require(acquired.submitted && acquired.success && acquired.producer_recording_retired &&
      acquired.producer_completion_valid && acquired.producer_completed < acquired.producer_fence,
      "Fixture did not reach a valid immutable-but-pending foreign-queue snapshot");
    std::printf("acquire: metadata=%d pixel_ready=%d status=%s producer=%llu completed=%llu retired=%d\n",
      int(metadata), int(packet.pixel_ready), capture::name(acquired.result),
      static_cast<unsigned long long>(acquired.producer_fence),
      static_cast<unsigned long long>(acquired.producer_completed), int(acquired.producer_recording_retired));

    bool copied = false;
    if (metadata && packet.pixel_ready) {
      capture::consumer_diagnostic consumer_result;
      copied = capture::copy_current(gpu.consumer_commands.native(), packet, gpu.destination.native(),
        D3D12_RESOURCE_STATE_COPY_DEST, &consumer_result);
      std::printf("copy: accepted=%d status=%s\n", int(copied), capture::name(consumer_result.result));
    }
    checked(close_list(gpu.consumer_commands), "Close consumer recording");
    ID3D12CommandList *consumer_lists[]{gpu.consumer_commands.value};
    // --expect-cycle is this schedule's control: the fixture itself queues the
    // one reverse Wait a cross-queue read of the pending snapshot would need
    // (the consumer waits for the producer's copy), which the production owner
    // never inserts. It must cycle, so the default mode's consumer progress is
    // evidence that the owner added no such Wait, not a property of the schedule.
    if (expect_cycle) checked(gpu.consumer->Wait(gpu.producer_done.value, 1), "Queue the control's reverse Wait");
    gpu.consumer->ExecuteCommandLists(1, consumer_lists);
    checked(gpu.consumer->Signal(gpu.game_gate.value, 1), "Queue application's later consumer signal");
    checked(gpu.consumer->Signal(gpu.consumer_done.value, 1), "Fence application consumer progress");
    checked(gpu.producer->Signal(gpu.producer_done.value, 1), "Fence application producer progress");

    const bool consumer_progressed = wait_until(gpu.consumer_done.value, 1, 250);
    const bool producer_progressed = gpu.producer_done->GetCompletedValue() >= 1;
    std::printf("before CPU rescue: consumer_progressed=%d producer_progressed=%d copied=%d\n",
      int(consumer_progressed), int(producer_progressed), int(copied));
    if (expect_cycle) {
      // Until 10-29 this mode required the production owner itself to copy
      // and cycle: it could pass only against an owner that inserted the
      // reverse Wait, which the shipping contract forbids, so it failed on
      // every production build.
      gpu.drain();
      require(!copied, "Production capture admitted a pending foreign-queue snapshot");
      require(!consumer_progressed && !producer_progressed,
        "The control's reverse Wait did not cycle the application schedule");
      std::puts("PASS: production refused the pending snapshot; one reverse Wait cycled both queues; CPU rescue drained both");
    } else {
      require(!copied && consumer_progressed,
        "Production capture injected a GPU dependency cycle into an acyclic application schedule");
      require(wait_until(gpu.producer_done.value, 1, 2000), "Original producer did not finish after natural consumer signal");
      // The deferred exact frame remains eligible when its immutable copy is
      // complete. Retry before the ordinary 250 ms freshness window expires;
      // neither metadata timestamps nor evaluation sequence are refreshed here.
      checked(gpu.consumer_allocator->Reset(), "Reset completed consumer allocator");
      checked(reset_list(gpu.consumer_commands, gpu.consumer_allocator.value, nullptr), "Start completion retry recording");
      capture::packet recovered;
      capture::capture_diagnostic recovered_status;
      require(capture::acquire(gpu.consumer.native(), 2, recovered, &recovered_status) && recovered.pixel_ready &&
        recovered.capture_id == ticket && recovered.metadata.sequence == input.sequence,
        "Exact deferred capture did not recover after natural producer completion");
      require_choice(gpu.consumer.native(), 2, true, recovered, recovered_status, false);
      capture::consumer_diagnostic recovered_copy;
      require(capture::copy_current(gpu.consumer_commands.native(), recovered, gpu.destination.native(),
        D3D12_RESOURCE_STATE_COPY_DEST, &recovered_copy), "Completed foreign-queue copy was rejected");
      capture::complete_frame(recovered, 2);
      checked(close_list(gpu.consumer_commands), "Close recovered consumer recording");
      gpu.consumer->ExecuteCommandLists(1, consumer_lists);
      checked(gpu.consumer->Signal(gpu.consumer_done.value, 3), "Fence completed-depth recovery");
      require(wait_until(gpu.consumer_done.value, 3, 5000), "Recovered depth copy failed to complete");
      std::printf("recovery: same_capture=%llu sequence=%llu pixel_ready=1 producer_completed=%llu\n",
        static_cast<unsigned long long>(recovered.capture_id),
        static_cast<unsigned long long>(recovered.metadata.sequence),
        static_cast<unsigned long long>(recovered_status.producer_completed));

      // Existing same-queue ordering must remain usable without waiting for the
      // CPU to observe producer completion. The new producer recording has been
      // open since the legitimate Reset above and its allocator remains alive.
      gpu.rescue_gate_value = 2;
      checked(gpu.producer->Wait(gpu.game_gate.value, 2), "Gate same-queue producer fixture");
      input.sequence = 2;
      input.tick = GetTickCount64();
      const auto same_ticket = capture::nominate_evaluation(gpu.producer_commands.native(), input,
        UINT64_MAX, &recorded);
      require(same_ticket && recorded.result == capture::status::recorded, "Record same-queue source");
      capture::finish(same_ticket, true);
      checked(close_list(gpu.producer_commands), "Close same-queue producer recording");
      gpu.producer->ExecuteCommandLists(1, producer_lists);
      capture::packet same_queue;
      capture::capture_diagnostic same_status;
      require(capture::acquire(gpu.producer.native(), 3, same_queue, &same_status) && same_queue.pixel_ready &&
        same_queue.capture_id == same_ticket && same_status.producer_completed < same_status.producer_fence,
        "Same-queue capture unnecessarily required CPU-visible producer completion");
      require_choice(gpu.producer.native(), 3, true, same_queue, same_status, false);
      checked(gpu.consumer_allocator->Reset(), "Reset completed consumer allocator for same-queue read");
      checked(reset_list(gpu.consumer_commands, gpu.consumer_allocator.value, nullptr), "Start same-queue consumer recording");
      require(capture::copy_current(gpu.consumer_commands.native(), same_queue, gpu.destination.native(),
        D3D12_RESOURCE_STATE_COPY_DEST), "Same-queue pending copy rejected");
      capture::complete_frame(same_queue, 3);
      checked(close_list(gpu.consumer_commands), "Close same-queue consumer recording");
      gpu.producer->ExecuteCommandLists(1, consumer_lists);
      checked(gpu.producer->Signal(gpu.producer_done.value, 4), "Fence same-queue copy");
      checked(gpu.game_gate->Signal(2), "Release intentional same-queue test gate");
      require(wait_until(gpu.producer_done.value, 4, 5000), "Same-queue copy failed to complete");
      std::puts("same-queue: pending producer accepted through queue ordering and copy completed");
      gpu.drain();
      std::puts("PASS: pending foreign producer was deferred; original application ordering completed without rescue");
    }
  }

  enum class pipeline_case {
    recorded, submitted, failed, missing, observation_reset, feedback_reset,
    reset_flag, epoch_change, layout_change, allocation_change, format_change, ambiguous
  };

  const char *name(pipeline_case value) {
    switch (value) {
      case pipeline_case::recorded: return "CPU-recorded successor";
      case pipeline_case::submitted: return "pending foreign-queue successor";
      case pipeline_case::failed: return "failed successor";
      case pipeline_case::missing: return "missing successor";
      case pipeline_case::observation_reset: return "observation revision changed";
      case pipeline_case::feedback_reset: return "feedback revision changed";
      case pipeline_case::reset_flag: return "explicit reset";
      case pipeline_case::epoch_change: return "provider epoch changed";
      case pipeline_case::layout_change: return "active depth crop changed";
      case pipeline_case::allocation_change: return "dynamic-resolution allocation changed";
      case pipeline_case::format_change: return "depth storage format changed";
      case pipeline_case::ambiguous: return "a second source evaluating on the viewport";
    }
    return "unknown";
  }

  void run_pipeline(pipeline_case scenario) {
    // Each case owns its queues and observer lifetime. Extra allocators outlive
    // the fixture's bounded drain, including the deliberately blocked submit.
    com_ptr<ID3D12CommandAllocator> newest_allocator, retired_allocator;
    fixture gpu;
    for (auto *allocator : {&newest_allocator, &retired_allocator})
      checked(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_ID3D12CommandAllocator,
        reinterpret_cast<void **>(allocator->put())), "Create pipeline allocator");

    capture::input input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = 47;
    input.sequence = 1;
    input.source_id = 51;
    input.viewport = 1;
    input.observation_revision = 7;
    input.feedback.revision = 11;
    input.resource = {gpu.source.native(), 64, 64, {0, 0, 64, 64}};
    input.native_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    input.proof = sunshine_scene_depth::state_proof::declared;
    input.valid_until = sunshine_scene_depth::lifetime::until_present;
    input.source = capture::retain_source(gpu.source.native());
    input.source_present_generation = capture::source_present_generation(input.source);
    require(bool(input.source), "Retain pipeline source");

    const auto record = [&](bool successful = true, std::uint64_t superseded = UINT64_MAX) {
      input.tick = GetTickCount64();
      capture::record_diagnostic diagnostic;
      const auto ticket = capture::nominate_evaluation(gpu.producer_commands.native(), input, superseded, &diagnostic);
      require(ticket && diagnostic.result == capture::status::recorded, "Record pipeline snapshot");
      capture::finish(ticket, successful);
      return ticket;
    };
    const auto submit = [&](UINT64 completion, ID3D12CommandAllocator *next_allocator, bool wait) {
      checked(close_list(gpu.producer_commands), "Close pipeline producer");
      ID3D12CommandList *lists[]{gpu.producer_commands.value};
      gpu.producer->ExecuteCommandLists(1, lists);
      checked(gpu.producer->Signal(gpu.producer_done.value, completion), "Fence pipeline producer");
      checked(reset_list(gpu.producer_commands, next_allocator, nullptr), "Retire pipeline producer recording");
      if (wait) require(wait_until(gpu.producer_done.value, completion, 5000), "Pipeline producer did not finish");
    };
    const auto consume = [&](const capture::packet &packet, UINT64 present) {
      require(capture::copy_current(gpu.consumer_commands.native(), packet, gpu.destination.native(),
        D3D12_RESOURCE_STATE_COPY_DEST), "Copy completed pipeline snapshot");
      capture::complete_frame(packet, present);
      checked(close_list(gpu.consumer_commands), "Close pipeline consumer");
      ID3D12CommandList *lists[]{gpu.consumer_commands.value};
      gpu.consumer->ExecuteCommandLists(1, lists);
      checked(gpu.consumer->Signal(gpu.consumer_done.value, present), "Fence pipeline consumer");
      require(wait_until(gpu.consumer_done.value, present, 2000), "Completed snapshot injected a queue wait");
      checked(gpu.consumer_allocator->Reset(), "Reset finished pipeline consumer allocator");
      checked(reset_list(gpu.consumer_commands, gpu.consumer_allocator.value, nullptr), "Restart pipeline consumer");
    };

    const auto first_ticket = record();
    submit(1, gpu.producer_next_allocator.value, true);
    capture::packet first;
    capture::capture_diagnostic first_diagnostic;
    const bool first_acquired = capture::acquire(gpu.consumer.native(), 1, first, &first_diagnostic);
    require_choice(gpu.consumer.native(), 1, first_acquired, first, first_diagnostic, false);
    std::printf("pipeline %s seed: selected=%llu ready=%d status=%s failure=%s\n", name(scenario),
      static_cast<unsigned long long>(first.metadata.sequence), int(first.pixel_ready),
      capture::name(first_diagnostic.result), capture::name(first_diagnostic.failure));
    require(first_acquired && first.pixel_ready &&
      first.capture_id == first_ticket, "Establish NGX pipeline with frame one");
    consume(first, 1);
    first = {};

    // Complete a second real frame without presenting it. When the next API
    // evaluation arrives, that immutable copy must survive pool reuse and be
    // available to effects while the CPU/GPU is still working on frame three.
    input.sequence = 2;
    const auto completed_ticket = record();
    submit(2, newest_allocator.value, true);
    input.sequence = 3;
    if (scenario == pipeline_case::observation_reset) ++input.observation_revision;
    if (scenario == pipeline_case::feedback_reset) ++input.feedback.revision;
    if (scenario == pipeline_case::reset_flag) input.feedback.reset = true;
    if (scenario == pipeline_case::epoch_change) ++input.epoch;
    if (scenario == pipeline_case::layout_change) input.resource.area.width = 32;
    // Dynamic resolution gives the same source a new allocation (Assassin's
    // Creed Shadows with FG on, 10-23); another storage format is another
    // encoding. The newest frame uses a second resource for either.
    com_ptr<ID3D12Resource> successor;
    if (scenario == pipeline_case::allocation_change || scenario == pipeline_case::format_change) {
      D3D12_HEAP_PROPERTIES heap{};
      heap.Type = D3D12_HEAP_TYPE_DEFAULT;
      D3D12_RESOURCE_DESC texture = gpu.source->GetDesc();
      if (scenario == pipeline_case::allocation_change) { texture.Width = 48; texture.Height = 40; }
      else texture.Format = DXGI_FORMAT_R16_FLOAT;
      checked(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture, D3D12_RESOURCE_STATE_COPY_SOURCE,
        nullptr, IID_ID3D12Resource, reinterpret_cast<void **>(successor.put())), "Create successor depth texture");
      const auto width = static_cast<std::uint32_t>(texture.Width);
      input.resource = {successor.native(), width, texture.Height, {0, 0, width, texture.Height}};
      input.source = capture::retain_source(successor.native());
      input.source_present_generation = capture::source_present_generation(input.source);
      require(bool(input.source), "Retain successor depth source");
    }
    // A second NGX feature (another source) evaluates the same viewport,
    // its depth refused before its copy existed: two active views.
    constexpr std::uint64_t second_source = 52;
    if (scenario == pipeline_case::missing) {
      capture::begin_evaluation(input.epoch, input.sequence, input.viewport, input.provider, input.source_id);
    } else if (scenario == pipeline_case::ambiguous) {
      capture::begin_evaluation(input.epoch, input.sequence, input.viewport, input.provider, second_source);
    } else {
      record(scenario != pipeline_case::failed);
      if (scenario == pipeline_case::submitted) {
        checked(gpu.producer->Wait(gpu.game_gate.value, 1), "Gate newest pipeline submission");
        submit(3, retired_allocator.value, false);
        require(gpu.producer_done->GetCompletedValue() < 3, "Newest pipeline producer was not pending");
      }
    }

    capture::packet selected;
    capture::capture_diagnostic diagnostic;
    const bool acquired = capture::acquire(gpu.consumer.native(), 2, selected, &diagnostic);
    require_choice(gpu.consumer.native(), 2, acquired, selected, diagnostic, false);
    // Selection does not consult observation or feedback revisions or the
    // reset flag: they are bookkeeping, not evidence against finished depth.
    // A reset starts a new scene-history segment; the depth stays valid. A
    // new extent or allocation of the same source (dynamic resolution) does
    // not refuse the completed frame either: it carries its own allocation
    // and rectangle. Nor does a failed successor or one refused before its
    // copy existed (missing): a missing frame of the source (10-28; until
    // then it revoked the completed frame). Only another storage format or
    // epoch does (format_changed).
    const bool allows_completed = scenario == pipeline_case::recorded || scenario == pipeline_case::submitted ||
      scenario == pipeline_case::observation_reset || scenario == pipeline_case::feedback_reset ||
      scenario == pipeline_case::reset_flag || scenario == pipeline_case::layout_change ||
      scenario == pipeline_case::allocation_change || scenario == pipeline_case::failed ||
      scenario == pipeline_case::missing;
    std::printf("pipeline %s: selected=%llu newest=%llu ready=%d status=%s selection=%s allocation=%ux%u active=%u,%u,%u,%u\n",
      name(scenario), static_cast<unsigned long long>(selected.metadata.sequence),
      static_cast<unsigned long long>(diagnostic.newest_sequence), int(selected.pixel_ready), capture::name(diagnostic.result),
      capture::name(diagnostic.selection), selected.width, selected.height, selected.area.left, selected.area.top,
      selected.area.width, selected.area.height);
    if (allows_completed) {
      require(acquired && selected.pixel_ready && selected.capture_id == completed_ticket &&
        selected.metadata.sequence == 2 && diagnostic.newest_sequence == 3 &&
        diagnostic.selection == capture::selection_reason::completed_snapshot,
        "Completed NGX frame was starved by a newer pending evaluation");
      // The completed frame keeps its own allocation and rectangle; the
      // successor's new size never relabels it.
      require(selected.width == 64 && selected.height == 64 && selected.area.left == 0 && selected.area.top == 0 &&
        selected.area.width == 64 && selected.area.height == 64, "Completed frame took its successor's size");
      // Submission behind the producer's blocked frame would hang here if the
      // production owner inserted a reverse GPU wait instead of using frame 2.
      consume(selected, 2);
      if (scenario == pipeline_case::submitted)
        require(gpu.producer_done->GetCompletedValue() < 3, "Consumer unexpectedly released the game's producer gate");
      if (scenario == pipeline_case::failed || scenario == pipeline_case::missing) {
        // The frame that stood in was shown: a subsequent valid but pending
        // attempt finds it consumed and never shows it again.
        input.sequence = 4;
        record();
        capture::packet after;
        capture::capture_diagnostic after_diagnostic;
        capture::acquire(gpu.consumer.native(), 3, after, &after_diagnostic);
        require(!after.pixel_ready && after.capture_id != completed_ticket &&
            after_diagnostic.selection == capture::selection_reason::completed_already_consumed &&
            after_diagnostic.consumed_completed_capture == completed_ticket,
          "A later pending evaluation showed the frame that stood in for a missing frame again");
      }
    } else {
      require(!selected.pixel_ready && selected.capture_id != completed_ticket,
        "Invalid/missing/changed input reused an older NGX snapshot");
      if (scenario == pipeline_case::format_change)
        require(diagnostic.selection == capture::selection_reason::format_changed,
          "A storage format change was not refused as format_changed");
      // The new epoch's frame names no completed snapshot of its own.
      if (scenario == pipeline_case::epoch_change)
        require(diagnostic.selection == capture::selection_reason::no_completed_snapshot && diagnostic.epoch == input.epoch,
          "An epoch change was not refused as the new epoch's no_completed_snapshot");
      if (scenario == pipeline_case::ambiguous) {
        // Two active views are an identity interruption: it revokes the
        // completed frame (admission watermark). Once the source supersedes
        // the second one, its next pending frame still finds the completed
        // frame from before the gap, which never returns.
        require(diagnostic.result == capture::status::ambiguous &&
            diagnostic.selection == capture::selection_reason::ambiguous_views,
          "A second source evaluating on the viewport was not ambiguous");
        input.sequence = 4;
        record(true, second_source);
        capture::packet after;
        capture::capture_diagnostic after_diagnostic;
        capture::acquire(gpu.consumer.native(), 3, after, &after_diagnostic);
        require(!after.pixel_ready && after.capture_id != completed_ticket &&
            after_diagnostic.selection == capture::selection_reason::completed_before_gap &&
            after_diagnostic.newest_sequence == 4,
          "The frame completed before an ambiguous interruption returned after it");
      }
    }
    gpu.drain();
    std::printf("PASS: pipeline %s\n", name(scenario));
  }

  void transition(ID3D12GraphicsCommandList *commands, ID3D12Resource *resource,
      D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    commands->ResourceBarrier(1, &barrier);
  }

  struct plane_readback {
    com_ptr<ID3D12Resource> buffer;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT rows{};
    UINT64 row_bytes{}, total{};

    void record(ID3D12Device *device, ID3D12GraphicsCommandList *commands, ID3D12Resource *texture, UINT plane) {
      const auto desc = texture->GetDesc();
      device->GetCopyableFootprints(&desc, plane, 1, 0, &footprint, &rows, &row_bytes, &total);
      const auto format = footprint.Footprint.Format;
      const bool planar = plane ?
        format == DXGI_FORMAT_R8_TYPELESS || format == DXGI_FORMAT_R8_UINT || format == DXGI_FORMAT_R8_UNORM :
        format == DXGI_FORMAT_R32_TYPELESS || format == DXGI_FORMAT_R32_FLOAT || format == DXGI_FORMAT_R32_UINT;
      require(planar && rows == desc.Height && row_bytes == desc.Width * (plane ? 1 : sizeof(float)) &&
        footprint.Footprint.Width == desc.Width && footprint.Footprint.Height == desc.Height &&
        footprint.Footprint.Depth == 1 && row_bytes <= footprint.Footprint.RowPitch && rows &&
        footprint.Offset + UINT64(rows - 1) * footprint.Footprint.RowPitch + row_bytes <= total,
        "Unexpected D32S8 planar readback footprint");
      D3D12_HEAP_PROPERTIES heap{};
      heap.Type = D3D12_HEAP_TYPE_READBACK;
      D3D12_RESOURCE_DESC storage{};
      storage.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
      storage.Width = total;
      storage.Height = storage.DepthOrArraySize = storage.MipLevels = storage.SampleDesc.Count = 1;
      storage.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      checked(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &storage, D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr, IID_ID3D12Resource, reinterpret_cast<void **>(buffer.put())), "Create content readback");
      D3D12_TEXTURE_COPY_LOCATION from{}, to{};
      from.pResource = texture;
      from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      from.SubresourceIndex = plane;
      to.pResource = buffer.value;
      to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      to.PlacedFootprint = footprint;
      commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }

    template<class Expected> void verify(UINT width, bool stencil, Expected expected, const char *message) {
      void *mapped{};
      const D3D12_RANGE range{static_cast<SIZE_T>(footprint.Offset), static_cast<SIZE_T>(total)};
      checked(buffer->Map(0, &range, &mapped), "Map completed content readback");
      bool matches = true;
      for (UINT y = 0; y < rows && matches; ++y) {
        const auto *row = static_cast<const unsigned char *>(mapped) + footprint.Offset + SIZE_T(y) * footprint.Footprint.RowPitch;
        for (UINT x = 0; x < width; ++x) {
          float actual{};
          if (stencil) actual = row[x];
          else std::memcpy(&actual, row + SIZE_T(x) * sizeof(float), sizeof(actual));
          const float wanted = expected(x, y);
          if (actual != wanted) {
            std::fprintf(stderr, "%s at (%u,%u): got %.9g expected %.9g\n", message, x, y, actual, wanted);
            matches = false;
            break;
          }
        }
      }
      const D3D12_RANGE no_write{0, 0};
      buffer->Unmap(0, &no_write);
      require(matches, message);
    }
  };

  enum class foreign_allocation { ngx, generic_preservation };
  // lineage_*: the viewport's SR snapshot beneath an FG input pending or
  // refused before its copy existed, which stands in for it (lineage_snapshot).
  enum class reclamation_case { consumed, completed, pending, missing, failed, lineage_pending, lineage_missing };

  const char *name(foreign_allocation value) {
    return value == foreign_allocation::ngx ? "NGX" : "Generic preservation";
  }
  const char *name(reclamation_case value) {
    switch (value) {
      case reclamation_case::consumed: return "consumed head";
      case reclamation_case::completed: return "unconsumed completed head";
      case reclamation_case::pending: return "pending successor";
      case reclamation_case::missing: return "missing successor";
      case reclamation_case::failed: return "failed successor";
      case reclamation_case::lineage_pending: return "SR snapshot beneath a pending FG input";
      case reclamation_case::lineage_missing: return "SR snapshot beneath a refused FG input";
    }
    return "unknown";
  }

  void run_foreign_reclamation(foreign_allocation allocation, reclamation_case scenario) {
    // Release every packet and retire both recordings before the foreign call.
    // Otherwise a consumer lease can accidentally hide pool reclamation bugs.
    constexpr unsigned width = 64, height = 64;
    com_ptr<ID3D12DescriptorHeap> descriptors;
    com_ptr<ID3D12Resource> generic_source;
    fixture gpu(width, height, true);
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV; heap.NumDescriptors = 2;
    checked(gpu.device->CreateDescriptorHeap(&heap, IID_ID3D12DescriptorHeap,
      reinterpret_cast<void **>(descriptors.put())), "Create reclamation DSV heap");
    D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    const auto source_dsv = descriptors->GetCPUDescriptorHandleForHeapStart();
    gpu.device->CreateDepthStencilView(gpu.source.value, &view, source_dsv);
    auto generic_dsv = source_dsv;
    generic_dsv.ptr += gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    if (allocation == foreign_allocation::generic_preservation) {
      D3D12_HEAP_PROPERTIES memory{};
      memory.Type = D3D12_HEAP_TYPE_DEFAULT;
      const auto description = gpu.source->GetDesc();
      checked(gpu.device->CreateCommittedResource(&memory, D3D12_HEAP_FLAG_NONE, &description,
        D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_ID3D12Resource,
        reinterpret_cast<void **>(generic_source.put())), "Create unrelated Generic depth source");
      gpu.device->CreateDepthStencilView(generic_source.value, &view, generic_dsv);
    }

    capture::input input;
    input.provider = sunshine_scene_depth::provider_kind::streamline;
    input.epoch = 47; input.sequence = 1; input.viewport = 1;
    input.source_id = (1ull << 63) | input.viewport;
    input.frame_generation_input = true;
    input.observation_revision = 7; input.feedback.revision = 8;
    input.resource = {gpu.source.native(), width, height, {0, 0, width, height}};
    input.native_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.proof = sunshine_scene_depth::state_proof::observed_nonzero;
    input.valid_until = sunshine_scene_depth::lifetime::at_call;
    input.force_snapshot = true;
    input.source = capture::retain_source(gpu.source.native());
    input.source_present_generation = capture::source_present_generation(input.source);
    require(bool(input.source), "Retain reclamation source");
    const capture::selection_policy fg{true, input.epoch, input.viewport};
    D3D12_RESOURCE_STATES source_state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    UINT64 producer_sequence{}, consumer_sequence{};
    const auto record = [&](capture::input value, float depth, bool successful = true,
        std::uint64_t superseded = UINT64_MAX) {
      if (source_state != D3D12_RESOURCE_STATE_DEPTH_WRITE)
        transition(gpu.producer_commands.value, gpu.source.value, source_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
      gpu.producer_commands->ClearDepthStencilView(source_dsv,
        D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, depth, 17, 0, nullptr);
      transition(gpu.producer_commands.value, gpu.source.value, D3D12_RESOURCE_STATE_DEPTH_WRITE,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      source_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      value.tick = GetTickCount64();
      capture::record_diagnostic diagnostic;
      const auto ticket = capture::nominate_evaluation(gpu.producer_commands.native(), value, superseded, &diagnostic);
      require(ticket && diagnostic.result == capture::status::recorded, "Record reclamation snapshot");
      capture::finish(ticket, successful);
      return ticket;
    };
    const auto submit = [&] {
      checked(close_list(gpu.producer_commands), "Close reclamation producer");
      ID3D12CommandList *lists[]{gpu.producer_commands.value};
      gpu.producer->ExecuteCommandLists(1, lists);
      checked(gpu.producer->Signal(gpu.producer_done.value, ++producer_sequence), "Fence reclamation producer");
      require(wait_until(gpu.producer_done.value, producer_sequence, 5000), "Reclamation producer did not finish");
      checked(gpu.producer_allocator->Reset(), "Reset retired reclamation producer allocator");
      checked(reset_list(gpu.producer_commands, gpu.producer_allocator.value, nullptr), "Retire reclamation producer recording");
    };
    transition(gpu.consumer_commands.value, gpu.destination.value, D3D12_RESOURCE_STATE_DEPTH_WRITE,
      D3D12_RESOURCE_STATE_COPY_DEST);
    const auto submit_consumer = [&] {
      checked(close_list(gpu.consumer_commands), "Close reclamation consumer");
      ID3D12CommandList *lists[]{gpu.consumer_commands.value};
      gpu.consumer->ExecuteCommandLists(1, lists);
      checked(gpu.consumer->Signal(gpu.consumer_done.value, ++consumer_sequence), "Fence reclamation consumer");
      require(wait_until(gpu.consumer_done.value, consumer_sequence, 5000), "Reclamation consumer did not finish");
      checked(gpu.consumer_allocator->Reset(), "Reset retired reclamation consumer allocator");
      checked(reset_list(gpu.consumer_commands, gpu.consumer_allocator.value, nullptr), "Retire reclamation consumer recording");
    };
    const auto consume = [&](capture::packet &packet, UINT64 present, float expected) {
      plane_readback bytes;
      require(capture::copy_current(gpu.consumer_commands.native(), packet, gpu.destination.native(),
        D3D12_RESOURCE_STATE_COPY_DEST), "Copy surviving SL snapshot");
      capture::complete_frame(packet, present);
      transition(gpu.consumer_commands.value, gpu.destination.value, D3D12_RESOURCE_STATE_COPY_DEST,
        D3D12_RESOURCE_STATE_COPY_SOURCE);
      bytes.record(gpu.device.value, gpu.consumer_commands.value, gpu.destination.value, 0);
      transition(gpu.consumer_commands.value, gpu.destination.value, D3D12_RESOURCE_STATE_COPY_SOURCE,
        D3D12_RESOURCE_STATE_COPY_DEST);
      submit_consumer();
      bytes.verify(width, false, [=](UINT, UINT) { return expected; }, "Foreign capture replaced SL depth bytes");
      packet = {};
    };
    std::uint64_t foreign_sequence{};
    D3D12_RESOURCE_STATES generic_state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    // The lineage cases establish the viewport's SR source (0), whose view
    // FG On's input then replaces: under the required FG scope the queue
    // stays the API's (the provider checks no association there), so they
    // do not ask for the SR association either.
    const bool lineage = scenario == reclamation_case::lineage_pending || scenario == reclamation_case::lineage_missing;
    const auto allocate_foreign = [&] {
      if (allocation == foreign_allocation::ngx) {
        auto foreign = input;
        foreign.provider = sunshine_scene_depth::provider_kind::ngx;
        foreign.frame_generation_input = false; foreign.force_snapshot = false;
        foreign.valid_until = sunshine_scene_depth::lifetime::until_present;
        foreign.source_id = 51; foreign.sequence = ++foreign_sequence;
        record(foreign, .875f);
      } else {
        // Use a distinct physical source and the real Generic copy API. Drop
        // its CPU lease, execute its GPU copy, then retire the recording before
        // checking SL. The pending SL successor remains on the producer list.
        if (generic_state != D3D12_RESOURCE_STATE_DEPTH_WRITE)
          transition(gpu.consumer_commands.value, generic_source.value, generic_state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        gpu.consumer_commands->ClearDepthStencilView(generic_dsv,
          D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, .875f, 29, 0, nullptr);
        transition(gpu.consumer_commands.value, generic_source.value, D3D12_RESOURCE_STATE_DEPTH_WRITE,
          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        generic_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        capture::record_diagnostic diagnostic;
        auto ticket = capture::record_preserved(gpu.consumer_commands.native(), generic_source.native(),
          generic_state, &diagnostic);
        require(bool(ticket) && diagnostic.result == capture::status::recorded && ticket.texture != generic_source.native(),
          "Record unrelated Generic preservation snapshot");
        ticket = {};
        submit_consumer();
      }
      sunshine_scene_depth::provider_kind provider{};
      std::uint64_t source_id{};
      require(lineage || (capture::provider_identity(gpu.consumer.native(), GetTickCount64(), provider, source_id) &&
        provider == input.provider && source_id == input.source_id),
        "Foreign allocation changed the established SL provider identity");
    };

    if (lineage) {
      // SR frame 1 is shown; SR frame 2 completes and its recording retires
      // unread; FG On: frame 3's FG input (DLSS-G's) is pending, or was
      // refused before its copy existed. It replaces the SR view (one
      // viewport), and the FG scope is required from here.
      auto sr = input;
      sr.frame_generation_input = false; sr.source_id = 0;
      const capture::selection_policy plain{};
      sr.sequence = 1;
      const auto shown = record(sr, .125f);
      submit();
      capture::packet first;
      require(capture::acquire(gpu.consumer.native(), 1, first, nullptr, plain) && first.pixel_ready &&
        first.capture_id == shown, "Establish SL SR before foreign reclamation");
      consume(first, 1, .125f);
      sr.sequence = 2;
      const auto standin = record(sr, .25f);
      submit();
      input.sequence = 3;
      if (scenario == reclamation_case::lineage_missing)
        capture::begin_evaluation(input.epoch, input.sequence, input.viewport, input.provider, input.source_id, 0);
      else record(input, .5f, true, 0); // The FG input remains unsubmitted.
      allocate_foreign();
      // The Present's idle sweep (poll): until 10-28 it released the SR
      // snapshot, readable and reclaimable at once, since no rule kept it.
      capture::poll();
      capture::packet selected;
      capture::capture_diagnostic diagnostic;
      const bool acquired = capture::acquire(gpu.consumer.native(), 2, selected, &diagnostic, fg);
      std::printf("foreign reclamation %s / %s: available=%d ready=%d selection=%s capture=%llu expected=%llu\n",
        name(allocation), name(scenario), int(acquired), int(selected.pixel_ready),
        capture::name(diagnostic.selection), static_cast<unsigned long long>(diagnostic.capture_id),
        static_cast<unsigned long long>(standin));
      require(acquired && selected.pixel_ready && selected.capture_id == standin &&
        diagnostic.selection == capture::selection_reason::lineage_snapshot && selected.metadata.sequence == 2 &&
        selected.metadata.source_id == 0 && !selected.metadata.frame_generation_input,
        "Foreign allocation or the idle sweep reclaimed the SR snapshot standing in for its FG input");
      consume(selected, 2, .25f);
      submit();
      gpu.drain();
      std::printf("PASS foreign reclamation: %s / %s keeps the SR snapshot that stands in for its FG input\n",
        name(allocation), name(scenario));
      return;
    }

    const auto first_ticket = record(input, .125f);
    submit();
    capture::packet first;
    require(capture::acquire(gpu.consumer.native(), 1, first, nullptr, fg) && first.pixel_ready &&
      first.capture_id == first_ticket, "Establish SL FG before foreign reclamation");
    consume(first, 1, .125f);
    std::uint64_t expected_ticket = first_ticket;
    const bool completed_successor = scenario != reclamation_case::consumed;
    const bool gap = scenario == reclamation_case::missing || scenario == reclamation_case::failed;
    if (completed_successor) {
      input.sequence = 2;
      expected_ticket = record(input, .25f);
      submit();
    }
    if (scenario == reclamation_case::pending || gap) {
      input.sequence = 3;
      if (scenario == reclamation_case::missing)
        capture::begin_evaluation(input.epoch, input.sequence, input.viewport, input.provider, input.source_id);
      else record(input, .5f, scenario != reclamation_case::failed); // New SL input remains unsubmitted.
    }
    allocate_foreign();

    capture::packet selected;
    capture::capture_diagnostic diagnostic;
    const bool acquired = capture::acquire(gpu.consumer.native(), 2, selected, &diagnostic, fg);
    require_choice(gpu.consumer.native(), 2, acquired, selected, diagnostic, true);
    std::printf("foreign reclamation %s / %s: available=%d ready=%d selection=%s capture=%llu expected=%llu repeated=%d\n",
      name(allocation), name(scenario), int(acquired), int(selected.pixel_ready),
      capture::name(diagnostic.selection), static_cast<unsigned long long>(diagnostic.capture_id),
      static_cast<unsigned long long>(expected_ticket), int(diagnostic.repeated_frame));
    if (completed_successor) {
      // A missing or failed head is a missing frame of the source (10-28;
      // until then it revoked the completed successor): that successor
      // stands in, as beneath a pending one, so an unrelated allocation must
      // not have reclaimed it either.
      require(acquired && selected.pixel_ready && selected.capture_id == expected_ticket &&
        selected.metadata.provider == sunshine_scene_depth::provider_kind::streamline &&
        selected.metadata.epoch == input.epoch && selected.metadata.source_id == input.source_id &&
        selected.metadata.viewport == input.viewport && selected.metadata.sequence == 2 &&
        selected.metadata.observation_revision == input.observation_revision &&
        selected.metadata.feedback.revision == input.feedback.revision,
        gap ? "Foreign capture reclaimed the completed SL FG snapshot beneath a missing/failed head" :
          "Foreign capture reclaimed the latest completed SL FG snapshot");
      consume(selected, 2, .25f);
      if (gap) {
        // Shown once: a later pending head plus another unrelated allocation
        // finds it consumed and never shows it again.
        input.sequence = 4;
        record(input, .625f);
        allocate_foreign();
        capture::packet after;
        capture::capture_diagnostic after_diagnostic;
        const bool after_acquired = capture::acquire(gpu.consumer.native(), 3, after, &after_diagnostic, fg);
        require_choice(gpu.consumer.native(), 3, after_acquired, after, after_diagnostic, true);
        require(!after.pixel_ready && after.capture_id != expected_ticket &&
          !after_diagnostic.repeated_frame && after_diagnostic.consumed_completed_capture == expected_ticket &&
          after_diagnostic.provider == input.provider && after_diagnostic.epoch == input.epoch &&
          after_diagnostic.source_id == input.source_id && after_diagnostic.viewport == input.viewport &&
          after_diagnostic.sequence == input.sequence,
          "Foreign allocation let a pending SL successor show the frame that stood in again");
      }
    } else {
      // The selector can report completed_not_older after identifying this
      // already-consumed head. Reuse consumes its explicit identity/repeated
      // evidence, not the diagnostic selection-reason label.
      require(!acquired && !selected.pixel_ready && diagnostic.repeated_frame && diagnostic.capture_id == expected_ticket &&
        diagnostic.provider == input.provider && diagnostic.epoch == input.epoch &&
        diagnostic.source_id == input.source_id && diagnostic.viewport == input.viewport && diagnostic.sequence == 1 &&
        diagnostic.finished && diagnostic.success && diagnostic.submitted && !diagnostic.invalid &&
        diagnostic.failure == capture::capture_failure::none,
        "Foreign capture erased the established SL FG nomination authority");
    }
    // Execute and retire the remaining NGX/SL recording only after checking
    // pending-head behavior. No outstanding recording or lease masks reclaim.
    submit();
    gpu.drain();
    std::printf("PASS foreign reclamation: %s / %s preserves SL authority and its completed snapshot\n", name(allocation), name(scenario));
  }

  void run_content(unsigned width, unsigned height) {
    require(width >= 16 && height >= 16 && width <= 8192 && height <= 8192, "Content size must be between 16 and 8192 pixels");
    // Declare resources before the fixture so exceptional cleanup drains the
    // queues before any descriptor or readback allocation can be destroyed.
    com_ptr<ID3D12DescriptorHeap> descriptors;
    plane_readback captured_depth, captured_stencil, source_depth, source_stencil;
    fixture gpu(width, height, true);
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    heap.NumDescriptors = 2;
    checked(gpu.device->CreateDescriptorHeap(&heap, IID_ID3D12DescriptorHeap,
      reinterpret_cast<void **>(descriptors.put())), "Create content DSV heap");
    D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    const auto source_dsv = descriptors->GetCPUDescriptorHandleForHeapStart();
    auto destination_dsv = source_dsv;
    destination_dsv.ptr += gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    gpu.device->CreateDepthStencilView(gpu.source.value, &view, source_dsv);
    gpu.device->CreateDepthStencilView(gpu.destination.value, &view, destination_dsv);

    capture::input input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = input.sequence = input.source_id = 1;
    input.tick = GetTickCount64();
    input.resource = {gpu.source.native(), width, height, {0, 0, width, height}};
    input.native_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.proof = sunshine_scene_depth::state_proof::observed_nonzero;
    input.valid_until = sunshine_scene_depth::lifetime::until_present;
    input.source = capture::retain_source(gpu.source.native());
    input.source_present_generation = capture::source_present_generation(input.source);
    require(bool(input.source), "Retain content source");

    // Independent foreground and background values make an incomplete later
    // pass distinguishable from the full scene consumed by the middleware.
    gpu.producer_commands->ClearDepthStencilView(source_dsv,
      D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, .125f, 17, 0, nullptr);
    for (unsigned band = 0; band < 4; ++band) {
      const D3D12_RECT rect{0, LONG(band * height / 4), LONG(width), LONG((band + 1) * height / 4)};
      gpu.producer_commands->ClearDepthStencilView(source_dsv, D3D12_CLEAR_FLAG_DEPTH,
        .125f * float(band + 1), 0, 1, &rect);
    }
    const D3D12_RECT character{LONG(width / 3), LONG(height / 4), LONG(2 * width / 3), LONG(3 * height / 4)};
    gpu.producer_commands->ClearDepthStencilView(source_dsv, D3D12_CLEAR_FLAG_DEPTH, .75f, 0, 1, &character);
    transition(gpu.producer_commands.value, gpu.source.value, D3D12_RESOURCE_STATE_DEPTH_WRITE,
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    capture::record_diagnostic recorded;
    const auto ticket = capture::nominate_evaluation(gpu.producer_commands.native(), input, UINT64_MAX, &recorded);
    require(ticket && recorded.result == capture::status::recorded, "Record the full NGX scene at the API boundary");
    std::printf("content record: ticket=%llu status=%s stage=%s\n",
      static_cast<unsigned long long>(ticket), capture::name(recorded.result), capture::name(recorded.stage));
    capture::finish(ticket, true);

    // Same address, different contents after evaluation: any live resource or
    // later-clear selection returns .875 instead of the original scene below.
    transition(gpu.producer_commands.value, gpu.source.value, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
      D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpu.producer_commands->ClearDepthStencilView(source_dsv, D3D12_CLEAR_FLAG_DEPTH, .875f, 0, 0, nullptr);
    transition(gpu.producer_commands.value, gpu.source.value, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    checked(close_list(gpu.producer_commands), "Close API content producer");
    ID3D12CommandList *producer_lists[]{gpu.producer_commands.value};
    gpu.producer->ExecuteCommandLists(1, producer_lists);
    checked(gpu.producer->Signal(gpu.producer_done.value, 1), "Fence API content producer");
    checked(reset_list(gpu.producer_commands, gpu.producer_next_allocator.value, nullptr), "Retire API content producer recording");
    require(wait_until(gpu.producer_done.value, 1, 5000), "API content producer did not finish");

    capture::packet packet;
    capture::capture_diagnostic acquired;
    require(capture::acquire(gpu.consumer.native(), 1, packet, &acquired) && packet.pixel_ready &&
      packet.capture_id == ticket && packet.texture != gpu.source.native(),
      "NGX capture did not return an independent API-boundary snapshot");
    require_choice(gpu.consumer.native(), 1, true, packet, acquired, false);
    gpu.consumer_commands->ClearDepthStencilView(destination_dsv,
      D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 0.f, 203, 0, nullptr);
    transition(gpu.consumer_commands.value, gpu.destination.value, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_DEST);
    require(capture::copy_current(gpu.consumer_commands.native(), packet, gpu.destination.native(), D3D12_RESOURCE_STATE_COPY_DEST),
      "Copy API snapshot through the production consumer path");
    capture::complete_frame(packet, 1);
    transition(gpu.consumer_commands.value, gpu.destination.value, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    captured_depth.record(gpu.device.value, gpu.consumer_commands.value, gpu.destination.value, 0);
    captured_stencil.record(gpu.device.value, gpu.consumer_commands.value, gpu.destination.value, 1);
    source_depth.record(gpu.device.value, gpu.consumer_commands.value, gpu.source.value, 0);
    source_stencil.record(gpu.device.value, gpu.consumer_commands.value, gpu.source.value, 1);
    checked(close_list(gpu.consumer_commands), "Close API content consumer");
    ID3D12CommandList *consumer_lists[]{gpu.consumer_commands.value};
    gpu.consumer->ExecuteCommandLists(1, consumer_lists);
    checked(gpu.consumer->Signal(gpu.consumer_done.value, 1), "Fence API content readbacks");
    require(wait_until(gpu.consumer_done.value, 1, 5000), "API content readbacks did not finish");

    captured_depth.verify(width, false, [&](UINT x, UINT y) {
      if (x >= UINT(character.left) && x < UINT(character.right) && y >= UINT(character.top) && y < UINT(character.bottom)) return .75f;
      for (unsigned band = 0; band < 4; ++band) if (y < (band + 1) * height / 4) return .125f * float(band + 1);
      return -1.f;
    }, "Captured depth differs from the complete API scene");
    captured_stencil.verify(width, true, [](UINT, UINT) { return 203.f; }, "Depth capture modified consumer stencil");
    source_depth.verify(width, false, [](UINT, UINT) { return .875f; }, "Post-evaluation source overwrite did not execute");
    source_stencil.verify(width, true, [](UINT, UINT) { return 17.f; }, "API capture modified original stencil");
    gpu.drain();
    std::printf("PASS: %ux%u D32S8 API snapshot matches all %llu original pixels; later source overwrite and both stencil planes exact; Generic queries=0\n",
      width, height, static_cast<unsigned long long>(width) * height);
  }
}

int main(int argc, char **argv) {
  const bool expect_cycle = argc == 2 && std::strcmp(argv[1], "--expect-cycle") == 0;
  const bool pipeline = argc == 2 && std::strcmp(argv[1], "--pipeline") == 0;
  const bool reclamation = argc == 2 && std::strcmp(argv[1], "--foreign-reclaim") == 0;
  const bool content = (argc == 2 || argc == 4) && std::strcmp(argv[1], "--content") == 0;
  if ((!content && argc > 2) || (argc == 2 && !expect_cycle && !pipeline && !content && !reclamation)) {
    std::fprintf(stderr, "Usage: %s [--expect-cycle|--pipeline|--foreign-reclaim|--content [width height]]\n", argv[0]);
    return 2;
  }
  try {
    if (content) {
      run_content(argc == 4 ? unsigned(std::stoul(argv[2])) : 64, argc == 4 ? unsigned(std::stoul(argv[3])) : 64);
    } else if (reclamation) {
      unsigned failures = 0;
      for (const auto allocation : {foreign_allocation::ngx, foreign_allocation::generic_preservation}) {
        for (const auto scenario : {reclamation_case::consumed, reclamation_case::completed, reclamation_case::pending,
          reclamation_case::missing, reclamation_case::failed, reclamation_case::lineage_pending,
          reclamation_case::lineage_missing}) {
          try { run_foreign_reclamation(allocation, scenario); }
          catch (const std::exception &error) {
            ++failures;
            std::fprintf(stderr, "FAIL foreign reclamation %s / %s: %s\n", name(allocation), name(scenario), error.what());
          }
        }
      }
      if (failures) return 1;
    } else if (pipeline) {
      for (const auto scenario : {pipeline_case::recorded, pipeline_case::submitted, pipeline_case::failed,
        pipeline_case::missing, pipeline_case::observation_reset, pipeline_case::feedback_reset,
        pipeline_case::reset_flag, pipeline_case::epoch_change, pipeline_case::layout_change,
        pipeline_case::allocation_change, pipeline_case::format_change, pipeline_case::ambiguous})
        run_pipeline(scenario);
    } else run(expect_cycle);
    return 0;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
  }
}
