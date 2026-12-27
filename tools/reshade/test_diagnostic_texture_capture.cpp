// SPDX-License-Identifier: GPL-3.0-only
// Functional GPU regression for the actual dump snapshot owner. No timing claim.
#include "streamline_depth_capture.h"
#include "depth_capture/state.h" // last_proven_state (test view)
#include "api_contract.h"
#include "streamline_native_observer.h"
#include "native_resource_identity.h"
#include "depth_view_format.h"
#include "freshness.h"
#include "test_game3d_clock.h"
#include <d3d11_1.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <future>
#include <stdexcept>
#include <string>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

// ReShade's header-only logging API locates these exports (the target logs
// synchronously, SUNSHINE_SYNCHRONOUS_LOG): a log sink only, kept for the
// cases that check what the capture owner reports.
extern "C" __declspec(dllexport) bool ReShadeRegisterAddon(void *, std::uint32_t) { return false; }
extern "C" __declspec(dllexport) void ReShadeUnregisterAddon(void *) {}
static std::mutex logged_lock;
static std::vector<std::string> logged_lines;
extern "C" __declspec(dllexport) void ReShadeLogMessage(void *, int, const char *message) {
  std::lock_guard lock(logged_lock);
  if (message && logged_lines.size() < 4096) logged_lines.emplace_back(message);
}

// Game time is the probe view's test clock (test_game3d_clock.h), engaged in
// main and moved only by hitch(), after the capture owner's pool work is
// done; every hitch follows the fixture's own gpu.wait(), which completes
// the producer queue's submitted work first (the fixture watches no ring:
// submit() signals no fence the barrier could wait for). --wall-clock runs
// it on the real clock.
namespace {
  namespace capture = sunshine_streamline::depth_capture;
  namespace observer = sunshine_streamline::native_observer;
  using Microsoft::WRL::ComPtr;
  using sunshine_game3d_fixture::fixture_clock;
  template<class T> std::uint64_t native(T *value) { return reinterpret_cast<std::uint64_t>(value); }
  // ReShade reports every game list's lifecycle from its proxy, in this order
  // around the native calls; these stand in for it. A runtime's own immediate
  // list is never reported and uses the native calls directly.
  void created(ID3D12GraphicsCommandList *list) { capture::observe_list_event(native(list), capture::list_event::created); }
  void destroyed(ID3D12GraphicsCommandList *list) { capture::observe_list_event(native(list), capture::list_event::destroyed); }
  HRESULT reset_list(ID3D12GraphicsCommandList *list, ID3D12CommandAllocator *allocator) {
    const auto result = list->Reset(allocator, nullptr);
    if (SUCCEEDED(result)) capture::observe_list_event(native(list), capture::list_event::reset);
    return result;
  }
  HRESULT close_list(ID3D12GraphicsCommandList *list) {
    capture::observe_list_event(native(list), capture::list_event::closed);
    return list->Close();
  }
  void execute(ID3D12CommandQueue *queue, ID3D12GraphicsCommandList *list) {
    ID3D12CommandList *lists[]{list}; queue->ExecuteCommandLists(1, lists);
  }
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
  void check(HRESULT value, const char *message) {
    if (FAILED(value)) { char text[256]; std::snprintf(text, sizeof(text), "%s: 0x%08lx", message, static_cast<unsigned long>(value)); throw std::runtime_error(text); }
  }
  D3D12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE type) { D3D12_HEAP_PROPERTIES value{}; value.Type = type; return value; }
  void transition(ID3D12GraphicsCommandList *list, ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{}; barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, 0, before, after}; list->ResourceBarrier(1, &barrier);
  }
  struct fixture {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12InfoQueue> debug_messages;
    ComPtr<ID3D12CommandQueue> queue, foreign_queue;
    ComPtr<ID3D12CommandAllocator> allocator, next_allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D11Device> host;
    ComPtr<ID3D11Device1> host1;
    ComPtr<ID3D11DeviceContext> context;
    std::uint64_t completion{};
    // A DIRECT list's methods through ID3D12GraphicsCommandList7::Barrier
    // (slot 80) before the observer installs any hook (empty without
    // CommandList7 on the list's own object): a runtime's per-object table as
    // D3D12Core 1.619 builds it holds these, none of the observer's hooks
    // (moved_table_clear_boundary).
    std::array<void *, 81> pristine_list{};
    // gpu_validation: the debug layer's GPU-based validation, which checks
    // every subresource's layout/state at execution. before_hooks runs on the
    // open list while its queues' methods are not hooked yet.
    explicit fixture(bool gpu_validation = false, void (*before_hooks)(fixture &) = nullptr) {
      ComPtr<ID3D12Debug> debug;
      if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
        debug->EnableDebugLayer();
        ComPtr<ID3D12Debug1> validation;
        if (gpu_validation) {
          check(debug.As(&validation), "GPU-based validation interface");
          validation->SetEnableGPUBasedValidation(TRUE);
        }
      } else require(!gpu_validation, "GPU-based validation needs the D3D12 debug layer");
      check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
      for (unsigned index = 0; factory->EnumAdapters1(index, &adapter) != DXGI_ERROR_NOT_FOUND; ++index) {
        DXGI_ADAPTER_DESC1 desc{}; adapter->GetDesc1(&desc);
        if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) break;
        adapter.Reset();
      }
      require(device != nullptr, "hardware D3D12 device unavailable");
      device.As(&debug_messages);
      D3D12_COMMAND_QUEUE_DESC queue_desc{}; queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
      check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "producer queue");
      check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&foreign_queue)), "independent queue");
      check(device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&allocator)), "allocator");
      check(device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&next_allocator)), "next allocator");
      check(device->CreateCommandList(0, queue_desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "command list");
      check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "completion fence");
      check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &host, nullptr, &context), "host D3D11 device");
      check(host.As(&host1), "host D3D11.1");
      capture::initialize(false);
      const auto prior = observer::counts();
      capture::input empty;
      require(!capture::record_diagnostic_texture(native(list.Get()), empty), "inactive capture accepted");
      const auto after = observer::counts();
      require(prior.observed == after.observed && prior.calls == after.calls, "inactive capture touched native observation");
      capture::initialize(true);
      capture::observe_queue(native(queue.Get())); capture::observe_queue(native(foreign_queue.Get()));
      created(list.Get());
      {
        ComPtr<ID3D12GraphicsCommandList7> version7;
        if (SUCCEEDED(list.As(&version7)) && static_cast<void *>(version7.Get()) == static_cast<void *>(list.Get())) {
          const auto *const table = *reinterpret_cast<void *const *const *>(list.Get());
          std::copy(table, table + pristine_list.size(), pristine_list.begin());
        }
      }
      if (before_hooks) before_hooks(*this);
      capture::want_depth();
      capture::observe_command(native(list.Get())); capture::poll();
      require(observer::states_ready(native(list.Get())) && observer::queue_ready(native(queue.Get())), "native observer not ready");
      check(close_list(list.Get()), "initial close");
      check(allocator->Reset(), "initial allocator reset");
      check(reset_list(list.Get(), allocator.Get()), "initial list reset");
    }
    void wait() {
      check(queue->Signal(fence.Get(), ++completion), "test signal");
      HANDLE event = CreateEventW(nullptr, false, false, nullptr);
      require(event != nullptr, "test event");
      const auto hr = fence->SetEventOnCompletion(completion, event);
      const auto outcome = SUCCEEDED(hr) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
      CloseHandle(event); require(outcome == WAIT_OBJECT_0, "test GPU completion timeout");
    }
    void submit() { check(close_list(list.Get()), "close"); execute(queue.Get(), list.Get()); }
    // The next recording, in a frame that wants depth.
    void reset() {
      capture::want_depth();
      check(next_allocator->Reset(), "spare allocator reset");
      check(reset_list(list.Get(), next_allocator.Get()), "reset producer recording");
      std::swap(allocator, next_allocator); capture::poll();
    }
    void check_debug_errors() {
      if (!debug_messages) return;
      bool clean = true;
      for (UINT64 i = 0; i != debug_messages->GetNumStoredMessagesAllowedByRetrievalFilter(); ++i) {
        SIZE_T size{}; check(debug_messages->GetMessage(i, nullptr, &size), "debug message size");
        std::vector<unsigned char> storage(size);
        auto *message = reinterpret_cast<D3D12_MESSAGE *>(storage.data());
        check(debug_messages->GetMessage(i, message, &size), "debug message");
        if (message->Severity == D3D12_MESSAGE_SEVERITY_ERROR || message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION) {
          std::fprintf(stderr, "D3D12 error %u: %s\n", unsigned(message->ID), message->pDescription); clean = false;
        }
      }
      require(clean, "observed-recording color snapshot produced D3D12 validation errors");
    }
    ~fixture() { capture::shutdown(); }
  };
  struct texture_case {
    ComPtr<ID3D12Resource> source, upload;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    unsigned bpp{}, width{64}, height{48};
    capture::input input;
    texture_case(fixture &gpu, DXGI_FORMAT format, unsigned bytes,
        D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE, bool retain_before_barrier = true,
        UINT16 mips = 1, UINT16 slices = 1, unsigned w = 64, unsigned h = 48) : bpp(bytes), width(w), height(h) {
      D3D12_RESOURCE_DESC desc{}; desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      desc.Width = width; desc.Height = height; desc.SampleDesc.Count = 1; desc.Format = format;
      desc.MipLevels = mips; desc.DepthOrArraySize = slices;
      desc.Flags = flags;
      auto properties = heap(D3D12_HEAP_TYPE_DEFAULT);
      check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&source)), "source texture");
      UINT64 size{}; gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &size);
      D3D12_RESOURCE_DESC buffer{}; buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width = size * 2;
      buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1; buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      properties = heap(D3D12_HEAP_TYPE_UPLOAD);
      check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)), "upload buffer");
      unsigned char *mapped{}; D3D12_RANGE no_read{}; check(upload->Map(0, &no_read, reinterpret_cast<void **>(&mapped)), "upload map");
      std::memset(mapped, 0, size * 2);
      for (unsigned image = 0; image != 2; ++image) for (unsigned y = 0; y != height; ++y) for (unsigned x = 0; x != width * bpp; ++x)
        mapped[image * size + y * footprint.Footprint.RowPitch + x] = static_cast<unsigned char>((x * 7 + y * 11 + image * 97) & 255);
      upload->Unmap(0, nullptr);
      if (retain_before_barrier) {
        input.source = capture::retain_source(native(source.Get())); require(bool(input.source), "retain typed source");
      }
      input.resource.native = native(source.Get()); input.resource.area = {4, 3, width - 8, height - 6};
      input.valid_until = sunshine_scene_depth::lifetime::at_call; input.force_snapshot = true;
      input.proof = sunshine_scene_depth::state_proof::declared;
      input.native_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      copy(gpu, 0);
      if (retain_before_barrier)
        transition(gpu.list.Get(), source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    void copy(fixture &gpu, unsigned image) {
      const auto desc = source->GetDesc(); UINT64 size{}; gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, nullptr, nullptr, nullptr, &size);
      D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
      src.pResource = upload.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; src.PlacedFootprint = footprint; src.PlacedFootprint.Offset = image * size;
      dst.pResource = source.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      gpu.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    void verify_host(fixture &gpu, const capture::diagnostic_texture &snapshot, unsigned image = 0,
        ID3D11Texture2D *already_open = nullptr, DXGI_FORMAT expected_format = DXGI_FORMAT_UNKNOWN) {
      require(snapshot.width == width && snapshot.height == height && snapshot.area.left == 4 && snapshot.area.width == width - 8,
        "allocation or tagged crop lost");
      ComPtr<ID3D11Texture2D> opened, staging;
      if (already_open) opened = already_open;
      else check(gpu.host1->OpenSharedResource1(reinterpret_cast<HANDLE>(snapshot.shared_handle), IID_PPV_ARGS(&opened)), "host shared texture open");
      if (expected_format == DXGI_FORMAT_UNKNOWN) expected_format = source->GetDesc().Format;
      D3D11_TEXTURE2D_DESC desc{}; opened->GetDesc(&desc);
      require(desc.Format == expected_format && snapshot.format == unsigned(expected_format),
        "shared host texture does not expose the captured typed format");
      desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      check(gpu.host->CreateTexture2D(&desc, nullptr, &staging), "host staging");
      gpu.context->CopyResource(staging.Get(), opened.Get());
      D3D11_MAPPED_SUBRESOURCE mapped{}; check(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "host readback");
      bool exact = true;
      for (unsigned y = 0; y != height; ++y) for (unsigned x = 0; x != width * bpp; ++x)
        exact &= static_cast<unsigned char *>(mapped.pData)[y * mapped.RowPitch + x] == static_cast<unsigned char>((x * 7 + y * 11 + image * 97) & 255);
      gpu.context->Unmap(staging.Get(), 0); require(exact, "snapshot changed with source mutation or lost raw bytes");
    }
  };
  struct consumer_fixture {
    fixture &gpu;
    ComPtr<ID3D12CommandAllocator> allocator, spare;
    ComPtr<ID3D12GraphicsCommandList> list;
    explicit consumer_fixture(fixture &value): gpu(value) {
      check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "consumer allocator");
      check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&spare)), "consumer spare allocator");
      check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "consumer list");
      created(list.Get());
      capture::observe_command(native(list.Get())); capture::poll();
      check(close_list(list.Get()), "consumer initial close");
      reset();
    }
    ~consumer_fixture() { destroyed(list.Get()); }
    void reset() {
      check(spare->Reset(), "consumer allocator reset");
      check(reset_list(list.Get(), spare.Get()), "consumer recording reset");
      std::swap(allocator, spare); capture::poll();
    }
    void submit() {
      check(close_list(list.Get()), "consumer close");
      execute(gpu.foreign_queue.Get(), list.Get());
    }
    void wait() {
      ComPtr<ID3D12Fence> fence;
      check(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "consumer completion fence");
      check(gpu.foreign_queue->Signal(fence.Get(), 1), "consumer completion signal");
      HANDLE event = CreateEventW(nullptr, false, false, nullptr); require(event != nullptr, "consumer event");
      const auto hr = fence->SetEventOnCompletion(1, event);
      const auto outcome = SUCCEEDED(hr) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
      CloseHandle(event); require(outcome == WAIT_OBJECT_0, "consumer GPU completion timeout");
    }
  };
  ComPtr<ID3D12Resource> destination(ID3D12Device *device, DXGI_FORMAT format, unsigned width = 64, unsigned height = 48) {
    D3D12_RESOURCE_DESC desc{}; desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width; desc.Height = height; desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1; desc.Format = format;
    const auto properties = heap(D3D12_HEAP_TYPE_DEFAULT);
    ComPtr<ID3D12Resource> result;
    check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc,
      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&result)), "consumer destination");
    return result;
  }
  // The queue waits for the gate's fence to reach 1, which the fixture
  // signals (open). Armed, a thread also opens it once limit_ms of real time
  // passed, so that a call which waits for the gated GPU work returns instead
  // of hanging, and finds the gate no longer closed.
  struct gate {
    ComPtr<ID3D12Fence> value;
    HANDLE opened {};
    std::thread opener;
    gate(ID3D12Device *device, ID3D12CommandQueue *queue) {
      check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&value)), "GPU test gate");
      check(queue->Wait(value.Get(), 1), "GPU test wait");
    }
    void arm(DWORD limit_ms = 10000) {
      opened = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      require(opened != nullptr, "GPU test gate event");
      opener = std::thread([this, limit_ms] {
        WaitForSingleObject(opened, limit_ms);
        value->Signal(1);
      });
    }
    bool closed() const { return value->GetCompletedValue() < 1; }
    void open() {
      if (opened) SetEvent(opened);
      check(value->Signal(1), "release GPU test gate");
    }
    ~gate() {
      if (opened) SetEvent(opened);
      if (opener.joinable()) opener.join();
      if (opened) CloseHandle(opened);
      value->Signal(1); // An assertion failure must not strand the GPU.
    }
  };
  // A call that must not wait for the GPU returned while the GPU work it reads
  // was still held behind an armed gate, which only the fixture or the gate's
  // limit opens: an event verdict (owner decision 11-02); the real time it
  // took is a MEASURE line. --wall-clock also holds it to the 100 ms it was
  // held to before the game clock.
  void returned_while_gated(const gate &held, std::uint64_t since, const char *what, const char *failure) {
    const auto elapsed = sunshine_game3d_fixture::game_clock::wall_now() - since;
    std::printf("MEASURE no GPU wait, %s: elapsed_ms=%llu\n", what, static_cast<unsigned long long>(elapsed));
    require(held.closed(), failure);
    if (fixture_clock().wall_clock()) require(elapsed < 100, failure);
  }
  struct readback {
    ComPtr<ID3D12Resource> bytes;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    readback(fixture &gpu, ID3D12Resource *texture) {
      const auto desc = texture->GetDesc(); UINT64 size{};
      gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &size);
      D3D12_RESOURCE_DESC buffer{}; buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width = size;
      buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
      buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      const auto properties = heap(D3D12_HEAP_TYPE_READBACK);
      check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&bytes)), "consumer readback");
    }
    void record(ID3D12GraphicsCommandList *list, ID3D12Resource *texture) {
      transition(list, texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      D3D12_TEXTURE_COPY_LOCATION from{}, to{};
      from.pResource = texture; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      to.pResource = bytes.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint = footprint;
      list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      transition(list, texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    void verify(unsigned width, unsigned height, unsigned bpp, unsigned image = 0) {
      unsigned char *mapped{}; check(bytes->Map(0, nullptr, reinterpret_cast<void **>(&mapped)), "consumer readback map");
      bool exact = true;
      for (unsigned y = 0; y != height; ++y) for (unsigned x = 0; x != width * bpp; ++x)
        exact &= mapped[y * footprint.Footprint.RowPitch + x] == static_cast<unsigned char>((x * 7 + y * 11 + image * 97) & 255);
      D3D12_RANGE no_write{}; bytes->Unmap(0, &no_write);
      require(exact, "auxiliary consumer copy changed native RGBA bytes");
    }
  };

  capture::diagnostic_ticket auxiliary_snapshot(fixture &gpu, bool shared, const capture::input &input,
      capture::record_diagnostic *diagnostic, capture::texture_state_policy policy) {
    return shared ? capture::record_diagnostic_texture(native(gpu.list.Get()), input, diagnostic, policy) :
      capture::record_local_texture(native(gpu.list.Get()), input, diagnostic, policy);
  }

  void first_recording_depth_capture(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    consumer_fixture consumer(gpu);
    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4, D3D12_RESOURCE_FLAG_NONE, false);
    gpu.submit(); gpu.wait(); gpu.reset(); // Finish the source upload on its own recording.
    require(!depth.input.source && !sunshine_native_identity::resource_cookie(depth.source.Get()),
      "first-resource fixture retained source identity before the observed barrier");

    // Hooks are already installed, but these native lists have never been
    // observed explicitly or Reset. CreateCommandList returns an open recording,
    // which ReShade reports as created.
    ComPtr<ID3D12CommandAllocator> empty_allocator, source_allocator;
    ComPtr<ID3D12GraphicsCommandList> empty_list, source_list;
    const auto fresh_list = [&](ComPtr<ID3D12CommandAllocator> &allocator,
        ComPtr<ID3D12GraphicsCommandList> &list) {
      check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)),
        "first-recording allocator");
      check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
        IID_PPV_ARGS(&list)), "first-recording command list");
      require(observer::get_recording_cookie(native(list.Get())) == 0,
        "fresh native command list already has a recording cookie");
      require(observer::states_ready(native(list.Get())), "fresh native list did not share installed hooks");
      created(list.Get());
    };
    fresh_list(empty_allocator, empty_list);
    fresh_list(source_allocator, source_list);

    // Neither this open command list nor this native resource has been
    // registered. Preserve the first ordinary transition before NGX supplies
    // the resource to retain_source. Upload left the source in COPY_DEST.
    transition(source_list.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
      D3D12_RESOURCE_STATE_COPY_SOURCE);
    const auto first_cookie = observer::get_recording_cookie(native(source_list.Get()));
    const auto first_source_cookie = sunshine_native_identity::resource_cookie(depth.source.Get());

    auto input = depth.input;
    input.source = capture::retain_source(native(depth.source.Get()));
    require(bool(input.source), "retain source after its first ordinary barrier");
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = 73; input.sequence = 1; input.source_id = 91; input.viewport = 0;
    input.tick = fixture_clock().now();
    input.native_state = 0; // NGX supplies no resource-state declaration.
    input.proof = sunshine_scene_depth::state_proof::observed_nonzero;
    capture::record_diagnostic diagnostic;
    const auto empty_ticket = capture::nominate_evaluation(native(empty_list.Get()), input, UINT64_MAX, &diagnostic);
    if (empty_ticket) capture::finish(empty_ticket, false); // Metadata-only nomination never authorizes pixels.
    require(diagnostic.result == capture::status::missing_state && diagnostic.stage == capture::record_stage::missing_state &&
        !diagnostic.observed && !diagnostic.copy_state_known,
      "fresh recording imported NGX state from another command list's source barrier");
    check(close_list(empty_list.Get()), "empty first-recording close");
    destroyed(empty_list.Get()); capture::command_destroyed(native(empty_list.Get()));

    input.sequence = 2; input.tick = fixture_clock().now();
    const auto ticket = capture::nominate_evaluation(native(source_list.Get()), input, UINT64_MAX, &diagnostic);
    if (ticket) capture::finish(ticket, diagnostic.result == capture::status::recorded);
    if (diagnostic.result != capture::status::recorded) std::fprintf(stderr,
      "first native barrier: result=%s stage=%s before_nomination_cookie=%llu nomination_cookie=%llu source_cookie_at_barrier=%llu observed=%u\n",
      capture::name(diagnostic.result), capture::name(diagnostic.stage), static_cast<unsigned long long>(first_cookie),
      static_cast<unsigned long long>(diagnostic.recording_cookie), static_cast<unsigned long long>(first_source_cookie), unsigned(diagnostic.observed));
    require(first_cookie && first_source_cookie && ticket && diagnostic.result == capture::status::recorded && diagnostic.observed &&
        !diagnostic.blocked && diagnostic.observed_state == D3D12_RESOURCE_STATE_COPY_SOURCE &&
        diagnostic.copy_state_known && diagnostic.copy_state == D3D12_RESOURCE_STATE_COPY_SOURCE &&
        diagnostic.used_observed_state && diagnostic.recording_cookie == first_cookie,
      "NGX nomination lost the first pre-retention resource barrier or replaced its recording identity");
    transition(source_list.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE); // Validate exact source-state restoration.
    check(close_list(source_list.Get()), "first-recording source close");
    execute(gpu.queue.Get(), source_list.Get()); gpu.wait();
    check(source_allocator->Reset(), "first-recording completed allocator reset");
    check(reset_list(source_list.Get(), source_allocator.Get()), "first-recording source retirement");
    capture::poll();

    capture::packet packet;
    capture::capture_diagnostic acquired;
    require(capture::acquire(native(gpu.foreign_queue.Get()), 1, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == ticket &&
        packet.metadata.provider == sunshine_scene_depth::provider_kind::ngx && !packet.metadata.frame_generation_input,
      "completed first-recording NGX depth was unavailable or changed provider role");
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R32_FLOAT);
    readback actual(gpu, target.Get());
    require(capture::copy_current(native(consumer.list.Get()), packet, native(target.Get()),
      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "first-recording NGX depth readback copy failed");
    actual.record(consumer.list.Get(), target.Get());
    capture::complete_frame(packet, 1);
    consumer.submit(); consumer.wait(); consumer.reset();
    actual.verify(depth.width, depth.height, depth.bpp);
    packet = {};
    capture::retire_source(input.provider, input.epoch, input.source_id);
    destroyed(source_list.Get()); capture::command_destroyed(native(source_list.Get()));
    capture::command_destroyed(native(consumer.list.Get()));
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS first native recording and resource: barrier before registration/Reset/retain_source preserves observed-only NGX depth and exact pixels; cross-recording state rejected%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // The Generic end-of-frame copy (record_preserved with generic::end_of_frame)
  // on real lists: a depth-stencil texture tracked from its creation state is
  // proven by each executed list's last barrier on that list's queue (or a
  // depth clear after it), and copied from that state on a recording that
  // names nothing about it. It is unproven on another queue, after a list the
  // hooks did not observe, and after a wildcard aliasing barrier that no later
  // barrier or clear on the same list follows. A copy whose proof changed
  // before its list executed, or that another queue executes, is discarded
  // (proven_state_changed).
  void proven_state_end_of_frame(fixture &gpu) {
    namespace generic = sunshine_api_contract::generic;
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    D3D12_RESOURCE_DESC desc{}; desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 64; desc.Height = 48; desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R32_TYPELESS; desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    const auto properties = heap(D3D12_HEAP_TYPE_DEFAULT);
    ComPtr<ID3D12Resource> depth;
    check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
      nullptr, IID_PPV_ARGS(&depth)), "proven-state depth");
    const auto source = native(depth.Get()), queue = native(gpu.queue.Get()), other = native(gpu.foreign_queue.Get());
    capture::resource_created(source, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    capture::proven_state proven;
    require(capture::last_proven_state(source, queue, proven) && proven.value == D3D12_RESOURCE_STATE_DEPTH_WRITE &&
        !proven.queue && capture::last_proven_state(source, other, proven),
      "a creation state did not hold on every queue before any list used the texture");

    // A recording that names nothing copies from the proven state; a
    // copy on another queue finds the proof on this one unproven.
    transition(gpu.list.Get(), depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_DEPTH_READ);
    gpu.submit(); gpu.wait(); gpu.reset();
    require(capture::last_proven_state(source, queue, proven) && proven.value == D3D12_RESOURCE_STATE_DEPTH_READ &&
        proven.queue == queue && !capture::last_proven_state(source, other, proven),
      "an executed list's barrier did not prove its state on that queue alone");
    capture::record_diagnostic diagnostic;
    auto ticket = capture::record_preserved(native(gpu.list.Get()), source, generic::end_of_frame, queue, &diagnostic);
    require(ticket && diagnostic.used_proven_state && diagnostic.copy_state == D3D12_RESOURCE_STATE_DEPTH_READ,
      "the end-of-frame copy did not use the proven state");
    gpu.submit(); gpu.wait(); gpu.reset();
    ticket = {};
    require(!capture::record_preserved(native(gpu.list.Get()), source, generic::end_of_frame, other, &diagnostic) &&
        diagnostic.stage == capture::record_stage::missing_state && !diagnostic.used_proven_state,
      "an end-of-frame copy for another queue used this queue's proof");
    require(!capture::record_preserved(native(gpu.list.Get()), source, generic::end_of_frame, 0, &diagnostic) &&
        diagnostic.stage == capture::record_stage::missing_state, "an end-of-frame copy without its queue used a proof");

    // A second reported list on the same queue changes the proof between
    // the copy's recording and its execution: the copy is discarded. It
    // returns to DEPTH_READ, so the recorded barrier stays legal.
    ComPtr<ID3D12CommandAllocator> other_allocator;
    ComPtr<ID3D12GraphicsCommandList> other_list;
    check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&other_allocator)), "proven-state allocator");
    check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, other_allocator.Get(), nullptr, IID_PPV_ARGS(&other_list)),
      "proven-state list");
    created(other_list.Get());
    auto changed = capture::proven_counts().changed_copies;
    ticket = capture::record_preserved(native(gpu.list.Get()), source, generic::end_of_frame, queue, &diagnostic);
    require(ticket && diagnostic.used_proven_state, "the end-of-frame copy was refused before the proof changed");
    transition(other_list.Get(), depth.Get(), D3D12_RESOURCE_STATE_DEPTH_READ, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    transition(other_list.Get(), depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_DEPTH_READ);
    check(close_list(other_list.Get()), "proven-state list close");
    execute(gpu.queue.Get(), other_list.Get());
    gpu.submit(); gpu.wait(); gpu.reset();
    require(capture::proven_counts().changed_copies == changed + 1, "a copy whose proof changed before its execution was kept");
    ticket = {};

    // Another queue executes a copy recorded for this one: discarded.
    ticket = capture::record_preserved(native(gpu.list.Get()), source, generic::end_of_frame, queue, &diagnostic);
    require(ticket && diagnostic.used_proven_state, "the end-of-frame copy was refused on its own queue");
    check(close_list(gpu.list.Get()), "proven-state foreign close");
    execute(gpu.foreign_queue.Get(), gpu.list.Get());
    {
      ComPtr<ID3D12Fence> fence;
      check(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "proven-state foreign fence");
      check(gpu.foreign_queue->Signal(fence.Get(), 1), "proven-state foreign signal");
      HANDLE event = CreateEventW(nullptr, false, false, nullptr); require(event != nullptr, "proven-state foreign event");
      const auto hr = fence->SetEventOnCompletion(1, event);
      const auto outcome = SUCCEEDED(hr) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
      CloseHandle(event); require(outcome == WAIT_OBJECT_0, "proven-state foreign completion timeout");
    }
    gpu.reset();
    require(capture::proven_counts().changed_copies == changed + 2, "a copy another queue executed was kept");
    ticket = {};
    // Each queue records its newest game execution (a copy deferred to its
    // frame's Present under frame generation needs one on its own queue).
    require(capture::game_executions_on(other) == capture::game_executions() &&
        capture::game_executions_on(queue) && capture::game_executions_on(queue) < capture::game_executions(),
      "the newest game execution per queue was not recorded");

    // A list the barrier hooks did not observe (Reset without ReShade's
    // lifecycle) leaves every texture unproven until an observed barrier
    // proves it.
    check(other_allocator->Reset(), "proven-state allocator reset");
    check(other_list->Reset(other_allocator.Get(), nullptr), "unreported recording");
    transition(other_list.Get(), depth.Get(), D3D12_RESOURCE_STATE_DEPTH_READ, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    check(other_list->Close(), "unreported close");
    const auto unobserved = capture::proven_counts().missed_reset;
    execute(gpu.queue.Get(), other_list.Get()); gpu.wait();
    require(capture::proven_counts().missed_reset > unobserved && !capture::last_proven_state(source, queue, proven) &&
        !capture::record_preserved(native(gpu.list.Get()), source, generic::end_of_frame, queue, &diagnostic) &&
        diagnostic.stage == capture::record_stage::missing_state,
      "a list the hooks did not observe left the texture proven");
    transition(gpu.list.Get(), depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_DEPTH_READ);
    gpu.submit(); gpu.wait(); gpu.reset();
    require(capture::last_proven_state(source, queue, proven) && proven.value == D3D12_RESOURCE_STATE_DEPTH_READ,
      "an observed barrier did not prove the texture again");

    // A wildcard aliasing barrier unproves every texture unless a later
    // barrier on the same list proves it.
    D3D12_RESOURCE_BARRIER alias{}; alias.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    gpu.list->ResourceBarrier(1, &alias);
    gpu.submit(); gpu.wait(); gpu.reset();
    require(!capture::last_proven_state(source, queue, proven), "a wildcard aliasing barrier left the texture proven");
    gpu.list->ResourceBarrier(1, &alias);
    transition(gpu.list.Get(), depth.Get(), D3D12_RESOURCE_STATE_DEPTH_READ, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpu.submit(); gpu.wait(); gpu.reset();
    require(capture::last_proven_state(source, queue, proven) && proven.value == D3D12_RESOURCE_STATE_DEPTH_WRITE,
      "a barrier after the aliasing barrier did not prove the texture");

    // A depth clear of subresource 0 needs DEPTH_WRITE (the D3D12 clear
    // contract): after a wildcard alias left it unproven, the clear on a list
    // with no barrier proves it again (depth_addon.cpp reports the clear).
    ComPtr<ID3D12DescriptorHeap> views;
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{}; heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV; heap_desc.NumDescriptors = 1;
    check(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views)), "proven-state DSV heap");
    D3D12_DEPTH_STENCIL_VIEW_DESC view{}; view.Format = DXGI_FORMAT_D32_FLOAT; view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    gpu.device->CreateDepthStencilView(depth.Get(), &view, views->GetCPUDescriptorHandleForHeapStart());
    gpu.list->ResourceBarrier(1, &alias);
    gpu.submit(); gpu.wait(); gpu.reset();
    require(!capture::last_proven_state(source, queue, proven), "a wildcard aliasing barrier left the texture proven");
    capture::observe_depth_clear(native(gpu.list.Get()), source);
    gpu.list->ClearDepthStencilView(views->GetCPUDescriptorHandleForHeapStart(), D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, nullptr);
    gpu.submit(); gpu.wait(); gpu.reset();
    require(capture::last_proven_state(source, queue, proven) && proven.value == D3D12_RESOURCE_STATE_DEPTH_WRITE && proven.queue == queue,
      "an executed depth clear did not prove DEPTH_WRITE");

    // A depth-stencil source the table does not track (a full table forgot
    // it; here it was never reported) is tracked again by Generic's copy: that
    // copy is refused, the next executed barrier proves it, and the copy after
    // it uses the proof.
    ComPtr<ID3D12Resource> forgotten;
    check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
      nullptr, IID_PPV_ARGS(&forgotten)), "untracked proven-state depth");
    const auto untracked = native(forgotten.Get());
    require(!capture::record_preserved(native(gpu.list.Get()), untracked, generic::end_of_frame, queue, &diagnostic) &&
        diagnostic.stage == capture::record_stage::missing_state, "an untracked depth-stencil source was copied without a proof");
    transition(gpu.list.Get(), forgotten.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_DEPTH_READ);
    gpu.submit(); gpu.wait(); gpu.reset();
    ticket = capture::record_preserved(native(gpu.list.Get()), untracked, generic::end_of_frame, queue, &diagnostic);
    require(ticket && diagnostic.used_proven_state && diagnostic.copy_state == D3D12_RESOURCE_STATE_DEPTH_READ,
      "Generic's copy did not track its forgotten depth-stencil source again");
    gpu.submit(); gpu.wait(); gpu.reset();
    ticket = {};
    destroyed(other_list.Get()); capture::command_destroyed(native(other_list.Get()));
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS Generic end-of-frame copy from the last proven state: creation and executed-list proofs per queue, "
      "discarded when the proof changed or another queue ran it, unproven after an unobserved list or a wildcard alias, "
      "proven again by a later barrier or a depth clear; an untracked depth-stencil source tracked again by Generic's copy%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // An upscaler evaluation's input for depth, which rests in the state the
  // SDK contract requires.
  capture::input evaluation_input(const texture_case &depth, std::uint64_t epoch, std::uint64_t source_id) {
    auto input = depth.input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = epoch; input.source_id = source_id; input.viewport = 0;
    input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
    input.native_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.proof = sunshine_scene_depth::state_proof::sdk_contract;
    return input;
  }

  // Game 3D saved off (the fixture's before_hooks): the game's upscaler calls
  // are hooked with its device, its queues' ExecuteCommandLists not before
  // the first frame Game 3D renders. No evaluation records pixels: not while
  // no frame ever wanted depth, and not before that hook is installed, since
  // the copy's execution would never be seen and its storage never fenced.
  void started_off(fixture &gpu) {
    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    auto input = evaluation_input(depth, 89, 99);
    capture::record_diagnostic diagnostic;
    const auto metadata_alone = [&] {
      ++input.sequence; input.tick = fixture_clock().now();
      input.source_present_generation = capture::source_present_generation(input.source);
      const auto ticket = capture::nominate_evaluation(native(gpu.list.Get()), input, UINT64_MAX, &diagnostic);
      capture::finish(ticket, true);
      return ticket && diagnostic.result == capture::status::inactive && diagnostic.stage == capture::record_stage::inactive;
    };
    require(metadata_alone(), "an evaluation recorded pixels before any frame wanted depth, or lost its nomination");
    capture::want_depth();
    require(!observer::queue_ready(native(gpu.queue.Get())) && metadata_alone(),
      "an evaluation recorded pixels while no hook observes submissions, or lost its nomination");
    capture::retire_source(input.provider, input.epoch, input.source_id);
    // The recording ends before the textures it names go.
    check(close_list(gpu.list.Get()), "saved-off close");
    check(gpu.allocator->Reset(), "saved-off allocator reset");
    check(reset_list(gpu.list.Get(), gpu.allocator.Get()), "saved-off list reset");
    std::puts("PASS Game 3D saved off: evaluations keep their metadata and record no pixels before a frame wants depth "
      "and before the submission hook is installed");
  }

  // Game 3D switched off in the game: from the first Present the association
  // window after the last frame that wanted depth, evaluations keep their
  // metadata and record no pixels, and a list's legacy barriers are not
  // followed, so that list is not observed and its execution leaves no state
  // proven. A hitch between two Presents ends nothing, and the next frame that
  // wants depth starts both again.
  void depth_unwanted(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    const auto source = native(depth.source.Get()), queue = native(gpu.queue.Get());
    capture::resource_created(source, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::proven_state proven;
    require(capture::last_proven_state(source, queue, proven), "unwanted depth: the source was not proven while a frame wanted depth");
    auto input = evaluation_input(depth, 90, 100);
    capture::record_diagnostic diagnostic;
    const auto evaluate = [&] {
      ++input.sequence; input.tick = fixture_clock().now();
      input.source_present_generation = capture::source_present_generation(input.source);
      const auto ticket = capture::nominate_evaluation(native(gpu.list.Get()), input, UINT64_MAX, &diagnostic);
      require(ticket != 0, "unwanted depth: an evaluation lost its nomination");
      capture::finish(ticket, true);
      return diagnostic.result;
    };
    const auto barrier_round = [&] {
      transition(gpu.list.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      transition(gpu.list.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    };
    fixture_clock().hitch(sunshine_freshness::association_ms + 20);
    require(evaluate() == capture::status::recorded, "unwanted depth: a hitch between two Presents ended the copies");
    capture::present(queue, 0);
    require(evaluate() == capture::status::inactive && diagnostic.stage == capture::record_stage::inactive,
      "an evaluation recorded pixels although no frame wanted depth for the association window");
    barrier_round();
    // The next frame wants depth while this recording is still open.
    capture::want_depth();
    barrier_round();
    require(evaluate() == capture::status::recorded && !diagnostic.observed,
      "a recording whose barriers were not all followed was taken as observed, or the next frame's copy was refused");
    gpu.submit(); gpu.wait(); gpu.reset();
    require(!capture::last_proven_state(source, queue, proven), "a list whose barriers were not followed left its texture proven");
    barrier_round();
    require(evaluate() == capture::status::recorded && diagnostic.observed, "the next recording was not observed again");
    gpu.submit(); gpu.wait(); gpu.reset();
    require(capture::last_proven_state(source, queue, proven) && proven.value == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
      "the next recording's barriers did not prove the texture again");
    capture::retire_source(input.provider, input.epoch, input.source_id);
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS Game 3D switched off and on: no pixels and no followed barriers from the first Present after the "
      "association window without a frame that wants depth, both back at the next one%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // Depth formats and shapes (depth_view_format.h): a float-16 depth, a
  // typeless one with or without a declared format, a mip chain and an array.
  // The snapshot keeps subresource 0's exact bytes and names the view the
  // shared rule resolves; a barrier on another mip leaves subresource 0.
  void depth_format_and_mips(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    consumer_fixture consumer(gpu);
    std::uint64_t sequence = 100, present = 100;
    using encoding = sunshine_scene_depth::depth_encoding;
    const auto capture_case = [&](DXGI_FORMAT format, unsigned bpp, UINT16 mips, UINT16 slices, DXGI_FORMAT declared,
        encoding kind, DXGI_FORMAT expected_view, DXGI_FORMAT typed) {
      texture_case depth(gpu, format, bpp, D3D12_RESOURCE_FLAG_NONE, slices == 1, mips, slices);
      gpu.submit(); gpu.wait(); gpu.reset(); // Subresource 0 reaches NON_PIXEL_SHADER_RESOURCE on a retired recording.
      auto input = depth.input;
      if (!input.source) input.source = capture::retain_source(native(depth.source.Get()));
      input.provider = sunshine_scene_depth::provider_kind::ngx;
      input.epoch = 75; input.source_id = 93; input.viewport = 0;
      input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
      input.source_present_generation = capture::source_present_generation(input.source);
      input.native_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      input.proof = sunshine_scene_depth::state_proof::sdk_contract;
      input.resource.native_format = std::uint32_t(declared);
      if (kind == encoding::linear_distance) {
        input.projection.encoding = kind; input.projection.direction_supplied = true;
        input.projection.raw_scale = 1; input.projection.raw_bias = 0;
      }
      input.sequence = ++sequence; input.tick = fixture_clock().now();
      if (mips > 1) {
        // Mip 3 leaves COPY_DEST on this recording; subresource 0 keeps no entry.
        D3D12_RESOURCE_BARRIER other{}; other.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        other.Transition = {depth.source.Get(), 3, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE};
        gpu.list->ResourceBarrier(1, &other);
      }
      capture::record_diagnostic diagnostic;
      const auto ticket = input.source ? capture::nominate_evaluation(native(gpu.list.Get()), input, UINT64_MAX, &diagnostic) :
        std::uint64_t{};
      if (expected_view == DXGI_FORMAT_UNKNOWN) {
        if (ticket) capture::finish(ticket, false);
        require(!input.source || (diagnostic.result == capture::status::unsupported_resource &&
            diagnostic.stage == capture::record_stage::resource_region),
          "an array or an undeclared linear R16_TYPELESS depth was captured");
        gpu.submit(); gpu.wait(); gpu.reset();
        capture::retire_source(input.provider, input.epoch, input.source_id);
        return;
      }
      require(ticket && diagnostic.result == capture::status::recorded && !diagnostic.observed && diagnostic.used_contract_state,
        "a supported depth format or mip chain was refused, or another mip's barrier became subresource 0's state");
      capture::finish(ticket, true);
      gpu.submit(); gpu.wait(); gpu.reset();
      capture::packet packet;
      capture::capture_diagnostic acquired;
      require(capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired) && packet.pixel_ready &&
          packet.capture_id == ticket && packet.srv_format == std::uint32_t(expected_view) &&
          packet.format == std::uint32_t(sunshine_depth_format::storage(format)),
        "the depth snapshot did not name its resolved view and storage");
      auto target = destination(gpu.device.Get(), typed);
      readback actual(gpu, target.Get());
      require(capture::copy_current(native(consumer.list.Get()), packet, native(target.Get()),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "depth-format consumer copy failed");
      actual.record(consumer.list.Get(), target.Get());
      capture::complete_frame(packet, present);
      consumer.submit(); consumer.wait(); consumer.reset();
      actual.verify(depth.width, depth.height, depth.bpp);
      packet = {};
      capture::retire_source(input.provider, input.epoch, input.source_id);
      capture::poll();
    };
    constexpr auto unknown = DXGI_FORMAT_UNKNOWN;
    capture_case(DXGI_FORMAT_R16_FLOAT, 2, 1, 1, unknown, encoding::linear_distance, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R16_FLOAT);
    capture_case(DXGI_FORMAT_R16_TYPELESS, 2, 1, 1, DXGI_FORMAT_R16_FLOAT, encoding::linear_distance, DXGI_FORMAT_R16_FLOAT,
      DXGI_FORMAT_R16_FLOAT);
    capture_case(DXGI_FORMAT_R16_TYPELESS, 2, 1, 1, unknown, encoding::device, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM);
    capture_case(DXGI_FORMAT_R16_TYPELESS, 2, 1, 1, unknown, encoding::linear_distance, unknown, unknown);
    capture_case(DXGI_FORMAT_R32_FLOAT, 4, 6, 1, unknown, encoding::device, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT);
    capture_case(DXGI_FORMAT_R32_FLOAT, 4, 1, 2, unknown, encoding::device, unknown, unknown);
    gpu.check_debug_errors();
    std::printf("PASS depth formats and mips: R16_FLOAT and declared R16_TYPELESS read as R16_FLOAT, undeclared device R16_TYPELESS as R16_UNORM, linear refused; mip 0 of a 6-mip chain with exact bytes, other mips' barriers ignored; arrays refused%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // NVIDIA's DLSS guide fixes every D3D12 input at NON_PIXEL_SHADER_RESOURCE for
  // the evaluation call. Engines often transition depth on an earlier command
  // list, so the evaluating recording has no entry for it (Hogwarts Legacy logged
  // missing_state for every NGX evaluation). Observed state still takes priority.
  void ngx_contract_depth_capture(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    consumer_fixture consumer(gpu);
    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    // The source reaches its contract state on a separate, retired recording.
    gpu.submit(); gpu.wait(); gpu.reset();
    auto input = depth.input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = 74; input.source_id = 92; input.viewport = 0;
    input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
    input.source_present_generation = capture::source_present_generation(input.source);
    input.native_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.proof = sunshine_scene_depth::state_proof::sdk_contract;
    capture::record_diagnostic diagnostic;
    const auto nominate = [&](std::uint64_t sequence) {
      input.sequence = sequence; input.tick = fixture_clock().now();
      return capture::nominate_evaluation(native(gpu.list.Get()), input, UINT64_MAX, &diagnostic);
    };

    // An unobserved source uses the SDK contract; the debug layer validates it.
    const auto ticket = nominate(1);
    require(ticket && diagnostic.result == capture::status::recorded && !diagnostic.observed &&
        diagnostic.copy_state_known && diagnostic.copy_state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE &&
        diagnostic.used_contract_state && !diagnostic.used_observed_state,
      "NGX contract state did not admit an unobserved evaluation input");
    capture::finish(ticket, true);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::packet packet;
    capture::capture_diagnostic acquired;
    require(capture::acquire(native(gpu.foreign_queue.Get()), 11, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == ticket && packet.metadata.provider == sunshine_scene_depth::provider_kind::ngx,
      "contract-state NGX depth was unavailable to its consumer");
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R32_FLOAT);
    readback actual(gpu, target.Get());
    require(capture::copy_current(native(consumer.list.Get()), packet, native(target.Get()),
      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "contract-state NGX depth consumer copy failed");
    actual.record(consumer.list.Get(), target.Get());
    capture::complete_frame(packet, 11);
    consumer.submit(); consumer.wait(); consumer.reset();
    actual.verify(depth.width, depth.height, depth.bpp);
    packet = {};

    // A state observed on the evaluating recording overrides the contract.
    transition(gpu.list.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
      D3D12_RESOURCE_STATE_COPY_SOURCE);
    const auto observed = nominate(2);
    require(observed && diagnostic.result == capture::status::recorded && diagnostic.observed &&
        diagnostic.copy_state == D3D12_RESOURCE_STATE_COPY_SOURCE && diagnostic.used_observed_state &&
        !diagnostic.used_contract_state, "NGX contract replaced state observed on the same recording");
    capture::finish(observed, true);
    // Observed COMMON is evidence against the contract, not an absent entry.
    transition(gpu.list.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    const auto common = nominate(3);
    if (common) capture::finish(common, false);
    require(diagnostic.result == capture::status::missing_state && diagnostic.observed &&
        diagnostic.observed_state == 0 && !diagnostic.copy_state_known,
      "NGX contract admitted a source observed in COMMON");
    transition(gpu.list.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_COMMON,
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.submit(); gpu.wait(); gpu.reset();
    // A contract proof without a usable state value remains unavailable.
    for (const auto hint : {0u, UINT32_MAX}) {
      input.native_state = hint;
      const auto missing = nominate(4 + hint % 2);
      if (missing) capture::finish(missing, false);
      require(diagnostic.result == capture::status::missing_state && !diagnostic.observed && !diagnostic.copy_state_known,
        "NGX contract proof without a state value admitted capture");
    }
    capture::retire_source(input.provider, input.epoch, input.source_id);
    capture::command_destroyed(native(consumer.list.Get()));
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS NGX SDK-contract input state: unobserved source uses NON_PIXEL_SHADER_RESOURCE with exact pixels; observed state wins; COMMON and absent values rejected%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // Copy-out on the producer queue (docs/reshade-sbs.md): a copy of a
  // source another queue reads is copied into add-on storage by the
  // add-on's own list on the producer queue, right after the game's
  // ExecuteCommandLists. That queue reads it once the producer fence
  // completed, before the game's recording is Reset (known gap C1 until
  // 10-27), and a later execution of that recording without Reset writes
  // only the snapshot's own storage: the reader keeps the first
  // execution's bytes. The source's first copy is copied out too (U-C1b):
  // its list last executed on a queue other than the reader's, so it took
  // copy-out storage at record time (until 10-27 only copies recorded after
  // a submission elsewhere did). Of a format with a stencil plane it copies
  // the depth plane alone: the debug layer refuses a copy that names the other
  // plane, which no barrier transitions.
  void copy_out_replay(fixture &gpu, DXGI_FORMAT format, std::uint64_t epoch, std::uint64_t present) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    consumer_fixture consumer(gpu);
    texture_case depth(gpu, format, 4);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::packet packet;
    capture::capture_diagnostic acquired;
    // The independent queue reads depth (acquire's choice).
    capture::acquire(native(gpu.foreign_queue.Get()), present, packet, &acquired);
    packet = {};
    auto input = depth.input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = epoch; input.source_id = 95; input.viewport = 0;
    input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
    input.source_present_generation = capture::source_present_generation(input.source);
    input.proof = sunshine_scene_depth::state_proof::sdk_contract;
    capture::record_diagnostic diagnostic;
    const auto nominate = [&](std::uint64_t sequence) {
      input.sequence = sequence; input.tick = fixture_clock().now();
      const auto ticket = capture::nominate_evaluation(native(gpu.list.Get()), input, UINT64_MAX, &diagnostic);
      require(ticket && diagnostic.result == capture::status::recorded, "copy-out: the depth copy was refused");
      capture::finish(ticket, true);
      return ticket;
    };
    // The first copy's list last ran on the producer queue, not the reader's:
    // it is copied out at its first submission, as the source's later
    // copies are.
    const auto made = capture::proven_counts().copied_out;
    const auto first = nominate(1);
    require(capture::testing::holds_copy_out_storage(first),
      "copy-out: a source's first copy on a list that last ran on another queue took no copy-out storage");
    gpu.submit(); gpu.wait();
    require(capture::proven_counts().copied_out == made + 1, "copy-out: a source's first copy was not copied out (U-C1b)");
    require(capture::acquire(native(gpu.foreign_queue.Get()), present + 1, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == first, "copy-out: a source's first copy was unreadable on another queue before its recording's Reset");
    packet = {};
    gpu.reset();
    const auto ticket = nominate(2);
    gpu.submit(); gpu.wait(); // Executed, completed, never Reset.
    require(capture::proven_counts().copied_out == made + 2, "copy-out: the second copy was not copied out");
    require(capture::acquire(native(gpu.foreign_queue.Get()), present + 2, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == ticket && packet.producer_queue == native(gpu.queue.Get()),
      "copy-out: the completed copy was unreadable on another queue before its recording's Reset");
    auto target = destination(gpu.device.Get(), format);
    readback actual(gpu, target.Get());
    require(capture::copy_current(native(consumer.list.Get()), packet, native(target.Get()),
      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "copy-out: the consumer copy failed");
    actual.record(consumer.list.Get(), target.Get());
    capture::complete_frame(packet, present + 2);
    // The game writes its source anew and executes the same closed recording
    // again, which copies the new pixels into the snapshot's own storage.
    ComPtr<ID3D12CommandAllocator> writer_allocator;
    ComPtr<ID3D12GraphicsCommandList> writer;
    check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&writer_allocator)), "writer allocator");
    check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, writer_allocator.Get(), nullptr,
      IID_PPV_ARGS(&writer)), "writer list");
    created(writer.Get());
    capture::observe_command(native(writer.Get()));
    transition(writer.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    {
      const auto desc = depth.source->GetDesc(); UINT64 size{};
      gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, nullptr, nullptr, nullptr, &size);
      D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
      src.pResource = depth.upload.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      src.PlacedFootprint = depth.footprint; src.PlacedFootprint.Offset = size;
      dst.pResource = depth.source.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      writer->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    transition(writer.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    check(close_list(writer.Get()), "writer close");
    execute(gpu.queue.Get(), writer.Get());
    execute(gpu.queue.Get(), gpu.list.Get());
    gpu.wait();
    require(capture::proven_counts().copied_out == made + 2, "copy-out: a replay was copied out again");
    consumer.submit(); consumer.wait(); consumer.reset();
    actual.verify(depth.width, depth.height, depth.bpp, 0);
    packet = {};
    gpu.reset();
    capture::retire_source(input.provider, input.epoch, input.source_id);
    destroyed(writer.Get()); capture::command_destroyed(native(writer.Get()));
    capture::command_destroyed(native(consumer.list.Get()));
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS copy-out on the producer queue (format %u): another queue reads a completed copy before its recording's Reset, "
      "and a replay of that recording leaves the read bytes unchanged%s\n", unsigned(format),
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // The submission hook opens and records a copy-out's list without the
  // capture lock (record_copy_out, 11-25), then executes it under the lock
  // only if every copy it records is unchanged. While it records, the
  // reading queue finds the copy pending, never a half-built copy-out. A copy
  // that changes meanwhile (its source retired, as when an NGX feature is
  // released, which invalidates it) leaves the list unexecuted (copy_out
  // lost): its copy-out storage keeps its bytes, it is never copied out, and
  // the ring's list is free again, so the next copy is copied out. The
  // shape is this case's own, so its storage is new (zeroed).
  void copy_out_lost_race(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    consumer_fixture consumer(gpu);
    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4, D3D12_RESOURCE_FLAG_NONE, true, 1, 1, 80, 60);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::packet packet;
    capture::capture_diagnostic acquired;
    // The independent queue reads depth (acquire's choice).
    capture::acquire(native(gpu.foreign_queue.Get()), 13000, packet, &acquired);
    packet = {};
    auto input = depth.input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = 78; input.source_id = 96; input.viewport = 0;
    input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
    input.source_present_generation = capture::source_present_generation(input.source);
    input.proof = sunshine_scene_depth::state_proof::sdk_contract;
    capture::record_diagnostic diagnostic;
    const auto nominate = [&](std::uint64_t sequence) {
      input.sequence = sequence; input.tick = fixture_clock().now();
      const auto ticket = capture::nominate_evaluation(native(gpu.list.Get()), input, UINT64_MAX, &diagnostic);
      require(ticket && diagnostic.result == capture::status::recorded, "copy-out race: the depth copy was refused");
      capture::finish(ticket, true);
      return ticket;
    };
    const auto counts = [] { return capture::proven_counts(); };
    const auto made = counts().copied_out, lost = counts().copy_out_lost;
    // A Present on the reading queue while the list records.
    struct pending_present {
      fixture *gpu{};
      std::uint64_t capture{}, present{};
      bool ran{}, read{};
    };
    const auto first = nominate(1);
    require(capture::testing::holds_copy_out_storage(first), "copy-out race: the first copy took no copy-out storage");
    pending_present during{&gpu, first, 13001};
    capture::testing::set_copy_out_hook([](void *value) {
      auto &state = *static_cast<pending_present *>(value);
      capture::packet seen;
      capture::capture_diagnostic seen_diagnostic;
      capture::acquire(native(state.gpu->foreign_queue.Get()), state.present, seen, &seen_diagnostic);
      state.read = seen.pixel_ready && seen.capture_id == state.capture;
      state.ran = true;
    }, &during);
    gpu.submit(); gpu.wait();
    capture::testing::set_copy_out_hook(nullptr, nullptr);
    require(during.ran && !during.read, "copy-out race: a Present while the copy-out list recorded read the copy");
    require(counts().copied_out == made + 1 && counts().copy_out_lost == lost,
      "copy-out race: an unchanged copy was not copied out after its list recorded without the lock");
    require(capture::acquire(native(gpu.foreign_queue.Get()), 13002, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == first, "copy-out race: the copied-out copy was unreadable on another queue");
    packet = {};
    gpu.reset();
    // The source is retired while the second copy's list records.
    const auto second = nominate(2);
    auto *storage = reinterpret_cast<ID3D12Resource *>(capture::testing::copy_out_resource(second));
    require(storage, "copy-out race: the second copy took no copy-out storage");
    storage->AddRef();
    struct retiring {
      capture::input *input{};
      bool ran{};
    } retire{&input};
    capture::testing::set_copy_out_hook([](void *value) {
      auto &state = *static_cast<retiring *>(value);
      capture::retire_source(state.input->provider, state.input->epoch, state.input->source_id);
      state.ran = true;
    }, &retire);
    gpu.submit(); gpu.wait();
    capture::testing::set_copy_out_hook(nullptr, nullptr);
    require(retire.ran && counts().copy_out_lost == lost + 1 && counts().copied_out == made + 1,
      "copy-out race: a list whose copy changed while it recorded was executed, or not counted as lost");
    // Never executed: the storage still holds the zeros it was created with.
    {
      constexpr auto rest = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
      readback bytes(gpu, storage);
      transition(consumer.list.Get(), storage, rest, D3D12_RESOURCE_STATE_COPY_SOURCE);
      D3D12_TEXTURE_COPY_LOCATION from{}, to{};
      from.pResource = storage; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      to.pResource = bytes.bytes.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint = bytes.footprint;
      consumer.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      transition(consumer.list.Get(), storage, D3D12_RESOURCE_STATE_COPY_SOURCE, rest);
      consumer.submit(); consumer.wait(); consumer.reset();
      unsigned char *mapped{};
      check(bytes.bytes->Map(0, nullptr, reinterpret_cast<void **>(&mapped)), "copy-out race readback map");
      bool zero = true;
      const auto row = bytes.footprint.Footprint.Width * depth.bpp;
      for (unsigned y = 0; y != bytes.footprint.Footprint.Height; ++y)
        for (unsigned x = 0; x != row; ++x) zero &= mapped[y * bytes.footprint.Footprint.RowPitch + x] == 0;
      D3D12_RANGE no_write{}; bytes.bytes->Unmap(0, &no_write);
      require(zero, "copy-out race: the list of a copy that changed while it recorded wrote its copy-out storage");
    }
    storage->Release();
    gpu.reset();
    // The ring's list is free again: a new source's copy is copied out.
    input.epoch = 79; input.source_id = 97;
    const auto third = nominate(1);
    gpu.submit(); gpu.wait();
    require(counts().copied_out == made + 2 && counts().copy_out_lost == lost + 1,
      "copy-out race: the copy after a lost race was not copied out");
    require(capture::acquire(native(gpu.foreign_queue.Get()), 13003, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == third, "copy-out race: the copy after a lost race was unreadable on another queue");
    packet = {};
    gpu.reset();
    capture::retire_source(input.provider, input.epoch, input.source_id);
    capture::command_destroyed(native(consumer.list.Get()));
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS copy-out recorded without the capture lock: a Present meanwhile finds the copy pending; a copy "
      "that changed meanwhile leaves its list unexecuted (lost) and its storage unwritten, and the next copy is copied "
      "out%s\n", gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // The queue that reads depth is the newest acquisition's (read_elsewhere),
  // as FG moves Present (Assassin's Creed Shadows 10-26): with FG off the
  // render queue presents and reads its own copies, copying none out; once
  // Present moves to DLSS-G's queue on the same device, the render queue's
  // copies are copied out and read there before any Reset (until 10-27 a
  // queue that had ever acquired never copied out, so every FG-on loss of
  // that log stayed), from the first one recorded after the move (U-C1b:
  // its list last ran on the render queue, no longer the reader's; until
  // 10-27 only from the copy after the first submission, so FG On showed
  // flat 2D for one or two Presents). A copy recorded before the move and
  // submitted after it takes an idle slot's cached storage at its
  // submission. With FG off again, a copy recorded once the source's copies
  // were submitted only on the reader's queue for the source age takes no
  // copy-out storage (until 10-27 it took it for good), nor does a copy on
  // a list never executed once that submission is the reader's: the idle
  // sweep releases its storage. Once FG options turned on, a copy recorded
  // and submitted on the reader's queue before Present moved is copied out
  // too (until 10-27 FG's first Present on another queue could not read it).
  // Attached to a resource (SetPrivateDataInterface), it is released with
  // that resource: it records the releasing thread and blocks it until its
  // gate opens. Static storage: a pool thread may still be inside Release
  // when the case ends.
  struct release_sentinel final : IUnknown {
    std::atomic<ULONG> references{1};
    std::atomic<DWORD> thread{};
    HANDLE gate{};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
      if (!out) return E_POINTER;
      *out = IsEqualGUID(iid, IID_IUnknown) ? static_cast<IUnknown *>(this) : nullptr;
      if (!*out) return E_NOINTERFACE;
      AddRef();
      return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() override {
      const auto left = --references;
      if (!left) {
        thread.store(GetCurrentThreadId());
        WaitForSingleObject(gate, INFINITE);
      }
      return left;
    }
  };
  constexpr GUID release_sentinel_guid{0x6d2f0b84, 0x1c3e, 0x4a97, {0xb2, 0x5d, 0x80, 0x4e, 0x17, 0xc9, 0x3a, 0x61}};
  void copy_out_reader_moves(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    // Another source of the same shape, whose retired copy leaves idle
    // storage below.
    texture_case spare(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    // A source of a shape no slot caches storage for, whose copy-out
    // storage must be allocated.
    texture_case odd(gpu, DXGI_FORMAT_R32_FLOAT, 4, D3D12_RESOURCE_FLAG_NONE, true, 1, 1, 72, 40);
    gpu.submit(); gpu.wait(); gpu.reset();
    auto input = depth.input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = 78; input.source_id = 96; input.viewport = 0;
    input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
    input.source_present_generation = capture::source_present_generation(input.source);
    input.proof = sunshine_scene_depth::state_proof::sdk_contract;
    capture::record_diagnostic diagnostic;
    const auto nominate = [&](std::uint64_t sequence) {
      input.sequence = sequence; input.tick = fixture_clock().now();
      const auto ticket = capture::nominate_evaluation(native(gpu.list.Get()), input, UINT64_MAX, &diagnostic);
      require(ticket && diagnostic.result == capture::status::recorded, "reader moves: the depth copy was refused");
      capture::finish(ticket, true);
      return ticket;
    };
    capture::packet packet;
    capture::capture_diagnostic acquired;
    const auto present = [&](ID3D12CommandQueue *queue, std::uint64_t index) {
      capture::acquire(native(queue), index, packet, &acquired);
      packet = {};
    };
    const auto counts = [] { return capture::proven_counts(); };
    const auto before = counts();
    const auto made = before.copied_out;
    // FG off: the render queue presents and reads its own copies. A copy
    // submitted on the reader's queue takes its submission's Present
    // (PD9: the stamp follows the reader through real submissions).
    present(gpu.queue.Get(), 12100);
    const auto first = nominate(1);
    gpu.submit();
    require(capture::testing::submitted_present(first) == capture::next_present_ordinal(),
      "reader moves: a copy submitted on the reader's queue was not stamped with its submission's Present (PD9)");
    gpu.wait(); gpu.reset();
    require(counts().copied_out == made, "reader moves: the reader's own copy was copied out");
    // FG on: Present moves to DLSS-G's queue. The first render-queue copy
    // recorded after that is copied out at its first submission and read
    // there before its recording's Reset.
    present(gpu.foreign_queue.Get(), 12101);
    const auto ticket = nominate(2);
    require(capture::testing::holds_copy_out_storage(ticket),
      "reader moves: the first render-queue copy after Present moved to another queue took no copy-out storage (U-C1b)");
    gpu.submit(); gpu.wait(); // Executed, completed, never Reset.
    require(counts().copied_out == made + 1,
      "reader moves: the first render-queue copy was not copied out once Present moved to another queue (U-C1b)");
    // PD9 (11-01): the render queue acquired depth before but is no longer
    // the reader, so its submission does not stamp the copy: it keeps its
    // call's stamp, which the FG frame's generated window counts from (a
    // sticky flag of that earlier acquisition stamped it, and generated
    // Presents after a freeze of the source age were mono).
    require(!capture::testing::submitted_present(ticket),
      "reader moves: a render-queue copy after Present moved to another queue was stamped with its submission's Present (PD9)");
    require(capture::acquire(native(gpu.foreign_queue.Get()), 12102, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == ticket && packet.producer_queue == native(gpu.queue.Get()),
      "reader moves: the completed copy was unreadable on the new presenting queue before its recording's Reset");
    packet = {};
    gpu.reset();
    // FG off again: the render queue reads. Past the source age of the last
    // submission elsewhere, a new copy takes no copy-out storage.
    present(gpu.queue.Get(), 12103);
    fixture_clock().hitch(sunshine_freshness::source_age_ms + 20);
    const auto own = nominate(3);
    require(!capture::testing::holds_copy_out_storage(own),
      "reader moves: a copy read on its own queue still took copy-out storage after FG went off");
    gpu.submit();
    // The render queue is the reader again: its submission stamps the copy
    // with its Present again (PD9; a reader that once moved away must not
    // stay unstamped, which would leave FG-off copies on their call's
    // stamp, the 10-27 P2 hitch case).
    require(capture::testing::submitted_present(own) == capture::next_present_ordinal(),
      "reader moves: a copy submitted on the render queue after it became the reader again was not stamped with its submission's Present (PD9)");
    gpu.wait(); gpu.reset();
    require(counts().copied_out == made + 1, "reader moves: a copy on the reader's queue was copied out");
    // A copy recorded while the render queue reads, submitted once Present
    // moved: copied out from an idle slot's cached storage of its shape (a
    // retired copy of another source of that shape here), with no
    // allocation on the submitting thread; without such storage it keeps
    // the Reset rule (unstored).
    const auto taken = counts().copy_out_taken;
    const auto late = nominate(4);
    require(!capture::testing::holds_copy_out_storage(late), "reader moves: a copy for the reader's queue took copy-out storage");
    {
      ComPtr<ID3D12CommandAllocator> spare_allocator;
      ComPtr<ID3D12GraphicsCommandList> spare_list;
      check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&spare_allocator)), "spare allocator");
      check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, spare_allocator.Get(), nullptr,
        IID_PPV_ARGS(&spare_list)), "spare list");
      created(spare_list.Get());
      capture::observe_command(native(spare_list.Get()));
      auto spare_input = spare.input;
      // Another API's namespace: the NGX head stays the depth source's.
      spare_input.provider = sunshine_scene_depth::provider_kind::streamline;
      spare_input.epoch = 79; spare_input.source_id = 97; spare_input.viewport = 0; spare_input.sequence = 1;
      spare_input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; spare_input.force_snapshot = false;
      spare_input.source_present_generation = capture::source_present_generation(spare_input.source);
      spare_input.proof = sunshine_scene_depth::state_proof::sdk_contract; spare_input.tick = fixture_clock().now();
      const auto retired = capture::nominate_evaluation(native(spare_list.Get()), spare_input, UINT64_MAX, &diagnostic);
      require(retired, "reader moves: the spare source's copy was refused");
      capture::finish(retired, true);
      check(close_list(spare_list.Get()), "spare list close");
      execute(gpu.queue.Get(), spare_list.Get());
      gpu.wait();
      capture::retire_source(spare_input.provider, spare_input.epoch, spare_input.source_id);
      destroyed(spare_list.Get()); capture::command_destroyed(native(spare_list.Get()));
      capture::poll();
    }
    present(gpu.foreign_queue.Get(), 12104);
    gpu.submit(); gpu.wait();
    require(counts().copied_out == made + 2 && counts().copy_out_taken == taken + 1,
      "reader moves: a copy recorded before Present moved was not copied out from idle storage at its submission");
    require(capture::acquire(native(gpu.foreign_queue.Get()), 12105, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == late, "reader moves: a copy recorded before Present moved was unreadable there before its Reset");
    packet = {};
    gpu.reset();
    // A list never executed runs where the newest DIRECT-list copy ran: with
    // FG off, the reader's own queue, so its copy takes no copy-out storage
    // (until 10-27 every new list's first copy allocated it, and the idle
    // sweep released it unused: a burst of allocations on the game's thread
    // for a game that pools its lists).
    present(gpu.queue.Get(), 12106);
    fixture_clock().hitch(sunshine_freshness::source_age_ms + 20);
    struct fresh_list {
      ComPtr<ID3D12CommandAllocator> allocator;
      ComPtr<ID3D12GraphicsCommandList> list;
      fresh_list(fixture &gpu) {
        check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "fresh allocator");
        check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
          "fresh list");
        created(list.Get());
        capture::observe_command(native(list.Get()));
      }
      ~fresh_list() { destroyed(list.Get()); capture::command_destroyed(native(list.Get())); }
    };
    const auto record_on = [&](fresh_list &fresh, capture::input &value, std::uint64_t sequence) {
      value.sequence = sequence; value.tick = fixture_clock().now();
      const auto ticket = capture::nominate_evaluation(native(fresh.list.Get()), value, UINT64_MAX, &diagnostic);
      require(ticket && diagnostic.result == capture::status::recorded, "reader moves: the fresh list's copy was refused");
      capture::finish(ticket, true);
      return ticket;
    };
    const auto run_on_reader = [&](fresh_list &fresh) {
      check(close_list(fresh.list.Get()), "fresh list close");
      execute(gpu.queue.Get(), fresh.list.Get());
      gpu.wait();
      capture::poll();
    };
    {
      fresh_list fresh(gpu);
      const auto predicted_before = counts().copy_out_predicted;
      const auto own = record_on(fresh, input, 5);
      require(!capture::testing::holds_copy_out_storage(own) && counts().copy_out_predicted == predicted_before,
        "reader moves: with FG off, a copy on a list never executed took copy-out storage");
      run_on_reader(fresh);
      require(counts().copied_out == made + 2, "reader moves: a fresh list's copy on the reader's queue was copied out");
    }
    // Once Present moved, such a copy takes copy-out storage; the idle sweep
    // releases it when the list ran on the reader's queue after all.
    {
      present(gpu.foreign_queue.Get(), 12107);
      fresh_list fresh(gpu);
      const auto predicted = record_on(fresh, input, 6);
      require(capture::testing::holds_copy_out_storage(predicted),
        "reader moves: once Present moved, a copy on a list never executed took no copy-out storage");
      // The idle sweep runs on the present thread (poll); the storage it
      // releases goes to a pool thread (10-27 review: a driver Release of 4K
      // storage there was an 8 ms "depth input observation" hitch). Its
      // resource carries a sentinel whose release blocks for 300 ms.
      static release_sentinel sentinel;
      sentinel.references = 1; sentinel.thread = 0;
      sentinel.gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      auto *storage = reinterpret_cast<ID3D12Resource *>(capture::testing::copy_out_resource(predicted));
      require(sentinel.gate && storage && SUCCEEDED(storage->SetPrivateDataInterface(release_sentinel_guid, &sentinel)),
        "reader moves: the predicted storage could not carry its release sentinel");
      sentinel.Release(); // The resource holds the only reference now.
      const auto released = counts().copy_out_released;
      present(gpu.queue.Get(), 12108);
      std::thread opener([] { Sleep(300); SetEvent(sentinel.gate); });
      run_on_reader(fresh);
      const DWORD swept_on = GetCurrentThreadId();
      for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
           !sentinel.thread.load() && std::chrono::steady_clock::now() < until;)
        Sleep(1);
      opener.join();
      require(sentinel.thread.load() && sentinel.thread.load() != swept_on,
        "reader moves: storage the idle sweep released was released on the present thread");
      for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);; Sleep(1)) {
        std::lock_guard lock(logged_lock);
        if (std::any_of(logged_lines.begin(), logged_lines.end(), [](const std::string &line) {
              return line.find("depth capture storage release took") != std::string::npos &&
                line.find("off the present thread (1 textures") != std::string::npos;
            })) break;
        require(std::chrono::steady_clock::now() < until, "reader moves: the slow pooled storage release was not logged");
      }
      require(!capture::testing::holds_copy_out_storage(predicted) && counts().copy_out_released == released + 1 &&
          counts().copied_out == made + 2,
        "reader moves: unused copy-out storage of a list that ran on the reader's queue was not released by the idle sweep");
    }
    // Copy-out storage that cannot be allocated leaves the copy to the Reset
    // rule (copy_out failed): the copy itself is recorded (until 10-27 the
    // whole copy was refused, and a list never executed retried the failing
    // allocation at every copy). A copy of that shape within the source age
    // does not try the allocation again on the game's thread (skipped; until
    // the 10-27 review every copy of every frame with FG On did).
    {
      present(gpu.foreign_queue.Get(), 12109);
      fresh_list fresh(gpu);
      auto odd_input = odd.input;
      odd_input.provider = sunshine_scene_depth::provider_kind::streamline;
      odd_input.epoch = 80; odd_input.source_id = 98; odd_input.viewport = 0;
      odd_input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; odd_input.force_snapshot = false;
      odd_input.source_present_generation = capture::source_present_generation(odd_input.source);
      odd_input.proof = sunshine_scene_depth::state_proof::sdk_contract;
      const auto failed = counts().copy_out_failed;
      const auto skipped = counts().copy_out_skipped;
      capture::testing::fail_copy_out_allocations(2);
      const auto unstored = record_on(fresh, odd_input, 1);
      require(!capture::testing::holds_copy_out_storage(unstored) && counts().copy_out_failed == failed + 1,
        "reader moves: a copy whose copy-out storage failed to allocate was not counted as copy_out failed");
      fresh_list again(gpu);
      const auto retried = record_on(again, odd_input, 2);
      capture::testing::fail_copy_out_allocations(0);
      require(!capture::testing::holds_copy_out_storage(retried) && counts().copy_out_failed == failed + 1 &&
          counts().copy_out_skipped == skipped + 1,
        "reader moves: a copy-out allocation that had just failed was tried again on the game's thread");
      present(gpu.queue.Get(), 12110);
      run_on_reader(fresh);
      run_on_reader(again);
      capture::retire_source(odd_input.provider, odd_input.epoch, odd_input.source_id);
    }
    // FG turned on while the render queue still presents: FG's first Present
    // moves Present to DLSS-G's queue after the frame's render-queue copy was
    // recorded and submitted, on a list that last ran there. That copy is
    // copied out and read on the new presenting queue before its Reset
    // (until 10-27 it kept the Reset rule, so FG's first Present was flat).
    {
      present(gpu.queue.Get(), 12111);
      capture::frame_generation_enabled(fixture_clock().now());
      const auto first = nominate(7);
      require(capture::testing::holds_copy_out_storage(first),
        "reader moves: FG turned on, a render-queue copy before Present moved took no copy-out storage");
      gpu.submit(); gpu.wait(); // Executed on the reader's queue, completed, never Reset.
      require(counts().copied_out == made + 3,
        "reader moves: FG turned on, a render-queue copy submitted before Present moved was not copied out");
      require(capture::acquire(native(gpu.foreign_queue.Get()), 12112, packet, &acquired) && packet.pixel_ready &&
          packet.capture_id == first,
        "reader moves: FG's first Present on another queue could not read the copy submitted before it moved");
      packet = {};
      gpu.reset();
      capture::frame_generation_enabled(0);
    }
    // FG turned on away from gameplay (a menu, a loading screen, saved
    // settings at boot): its first FG frame comes more than the source age
    // after the options call. The window opens again at that frame's first
    // FG activity (an FG frame's begin, or DLSS-G's NGX evaluation, which has
    // no options call at all), so FG's first Present on DLSS-G's queue reads
    // that frame's render-queue copy (until the 10-27 review the window had
    // lapsed, the copy kept the Reset rule and that Present was flat). The
    // move is counted, and not as unreadable.
    {
      present(gpu.queue.Get(), 12120);
      capture::frame_generation_enabled(fixture_clock().now());
      fixture_clock().hitch(sunshine_freshness::source_age_ms + 20);
      const auto moves = counts().reader_moves, unreadable = counts().reader_move_unreadable;
      capture::frame_generation_activity(fixture_clock().now());
      const auto first = nominate(8);
      require(capture::testing::holds_copy_out_storage(first),
        "reader moves: FG's first frame, later than the source age after FG turned on, took no copy-out storage");
      gpu.submit(); gpu.wait(); // Executed on the reader's queue, completed, never Reset.
      require(counts().copied_out == made + 4,
        "reader moves: FG's first frame's render-queue copy, long after FG turned on, was not copied out");
      require(capture::acquire(native(gpu.foreign_queue.Get()), 12121, packet, &acquired) && packet.pixel_ready &&
          packet.capture_id == first,
        "reader moves: FG's first Present on another queue, long after FG turned on, could not read its frame's copy");
      packet = {};
      require(counts().reader_moves == moves + 1 && counts().reader_move_unreadable == unreadable,
        "reader moves: Present's move to another queue was not counted, or counted as unreadable");
      gpu.reset();
      capture::frame_generation_enabled(0);
      // With no window, a reader's own copy keeps the Reset rule: the first
      // acquisition after Present moved has no ready pixels, and says so
      // (a new source of the namespace, with no older copy readable there).
      present(gpu.queue.Get(), 12122);
      auto fresh_source = spare.input;
      fresh_source.provider = sunshine_scene_depth::provider_kind::ngx;
      fresh_source.epoch = 78; fresh_source.source_id = 99; fresh_source.viewport = 0; fresh_source.sequence = 10;
      fresh_source.valid_until = sunshine_scene_depth::lifetime::until_evaluation; fresh_source.force_snapshot = false;
      fresh_source.source_present_generation = capture::source_present_generation(fresh_source.source);
      fresh_source.proof = sunshine_scene_depth::state_proof::sdk_contract; fresh_source.tick = fixture_clock().now();
      const auto own = capture::nominate_evaluation(native(gpu.list.Get()), fresh_source, UINT64_MAX, &diagnostic);
      require(own && diagnostic.result == capture::status::recorded, "reader moves: the new source's copy was refused");
      capture::finish(own, true);
      require(!capture::testing::holds_copy_out_storage(own), "reader moves: a copy outside every FG window took copy-out storage");
      gpu.submit(); gpu.wait();
      const auto unreadable_before = counts().reader_move_unreadable;
      capture::acquire(native(gpu.foreign_queue.Get()), 12123, packet, &acquired);
      require(!packet.pixel_ready && counts().reader_move_unreadable == unreadable_before + 1,
        "reader moves: a move whose first acquisition had no ready pixels was not counted as unreadable");
      packet = {};
      gpu.reset();
      capture::retire_source(fresh_source.provider, fresh_source.epoch, fresh_source.source_id);
    }
    // The independent queue reads again, as the later cases expect.
    present(gpu.foreign_queue.Get(), 12113);
    capture::retire_source(input.provider, input.epoch, input.source_id);
    capture::poll();
    gpu.check_debug_errors();
    const auto after = counts();
    std::printf("MEASURE copy-out U-C1b made=%llu predicted=%llu taken=%llu released=%llu snapshot_bytes=%llu\n",
      static_cast<unsigned long long>(after.copied_out - before.copied_out),
      static_cast<unsigned long long>(after.copy_out_predicted - before.copy_out_predicted),
      static_cast<unsigned long long>(after.copy_out_taken - before.copy_out_taken),
      static_cast<unsigned long long>(after.copy_out_released - before.copy_out_released),
      static_cast<unsigned long long>(depth.width) * depth.height * depth.bpp);
    std::printf("PASS copy-out follows the reader: a queue that read its own depth copies out from its first copy once "
      "Present moves to another queue (a copy recorded before the move from idle storage), takes no copy-out storage once "
      "it reads again, and releases unused predicted storage%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // Two sources of different depth shapes taking turns (dynamic resolution,
  // or an upscaler's input beside frame generation's): each source's newest
  // two copies keep their slots, and from then on every copy reuses cached
  // storage of its own shape and allocates nothing on the game's thread. A
  // shape no copy reused for ten seconds gives its storage up, and so does one
  // the game left for another where the idle budget cannot hold both.
  void cached_storage_per_shape(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    // Shapes no other case caches storage for.
    texture_case wide(gpu, DXGI_FORMAT_R32_FLOAT, 4, D3D12_RESOURCE_FLAG_NONE, true, 1, 1, 88, 44);
    texture_case small(gpu, DXGI_FORMAT_R32_FLOAT, 4, D3D12_RESOURCE_FLAG_NONE, true, 1, 1, 56, 52);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::input sources[]{evaluation_input(wide, 91, 101), evaluation_input(small, 91, 102)};
    sources[1].viewport = 1;
    std::uint64_t sequence{};
    unsigned allocations{};
    const auto record = [&](capture::input &input) {
      input.sequence = ++sequence; input.tick = fixture_clock().now();
      input.source_present_generation = capture::source_present_generation(input.source);
      capture::record_diagnostic diagnostic;
      capture::testing::set_allocation_hook([](void *count) { ++*static_cast<unsigned *>(count); }, &allocations);
      const auto ticket = capture::nominate_evaluation(native(gpu.list.Get()), input, UINT64_MAX, &diagnostic);
      capture::testing::set_allocation_hook(nullptr, nullptr);
      require(ticket && diagnostic.result == capture::status::recorded, "cached storage: a copy was refused");
      capture::finish(ticket, true);
    };
    const auto turn = [&] {
      for (auto &input : sources) { record(input); gpu.submit(); gpu.wait(); gpu.reset(); }
    };
    turn(); turn();
    const auto first = allocations;
    require(first >= 2, "cached storage: another case left storage of these shapes");
    for (unsigned i = 0; i != 6; ++i) turn();
    if (allocations != first)
      throw std::runtime_error("cached storage: " + std::to_string(allocations - first) +
        " of 12 copies allocated although a free slot held storage of their shape");
    // Without a copy for less than ten seconds the storage stays. poll() is
    // the idle sweep: the first one after a gap retires the newest copies too.
    fixture_clock().hitch(9000); capture::poll();
    turn();
    require(allocations == first, "cached storage: idle storage was released within ten seconds");
    fixture_clock().hitch(sunshine_freshness::association_ms); capture::poll();
    fixture_clock().hitch(10000); capture::poll();
    turn();
    require(allocations > first, "cached storage: idle storage was kept past ten seconds");
    for (const auto &input : sources) capture::retire_source(input.provider, input.epoch, input.source_id);
    capture::poll();
    // One source leaves a shape for another, each as large as half the idle
    // budget: its storage makes room, so only the new shape's first copies
    // allocate.
    fixture_clock().hitch(10000); capture::poll();
    capture::input left = evaluation_input(wide, 91, 103), entered = evaluation_input(small, 91, 103);
    const auto copies = [&](capture::input &input, unsigned count) {
      const auto before = allocations;
      for (unsigned i = 0; i != count; ++i) {
        record(input); gpu.submit(); gpu.wait();
        capture::testing::weigh_snapshot_storage(128ull << 20);
        fixture_clock().hitch(16); gpu.reset();
      }
      return allocations - before;
    };
    copies(left, 4); copies(entered, 4);
    if (const auto again = copies(entered, 8))
      throw std::runtime_error("cached storage: " + std::to_string(again) +
        " of 8 copies allocated while storage of the shape the game left kept the idle budget");
    capture::retire_source(left.provider, left.epoch, left.source_id);
    capture::poll(); fixture_clock().hitch(10000); capture::poll();
    // Nothing polls while Game 3D is off: the game's Presents sweep instead,
    // so storage no copy reused for ten seconds goes all the same. Of the two
    // copies after it, one takes over the storage of the newest before it.
    auto unpolled = evaluation_input(wide, 91, 104);
    copies(unpolled, 2);
    const auto polled = allocations;
    for (const auto ms : {16, 10000}) {
      fixture_clock().hitch(ms); capture::present(native(gpu.queue.Get()), 0);
    }
    capture::want_depth(); record(unpolled); record(unpolled);
    require(allocations > polled, "cached storage: idle storage was kept past ten seconds while nothing polled");
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::retire_source(unpolled.provider, unpolled.epoch, unpolled.source_id);
    capture::poll(); fixture_clock().hitch(10000); capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS cached snapshot storage: sources of two shapes taking turns reuse storage of their own shape "
      "(%u allocations, all in the first two turns), which is released after ten seconds without a copy, by the game's "
      "Presents too where nothing polls, and makes room in the idle budget for the shape copied last%s\n", first,
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // An SR evaluation's nomination in progress is pending, not a refused
  // attempt. A Present on the presenting queue (another thread's) that lands
  // while the game's thread is inside an SR evaluate, as when its copy
  // allocates storage for a new dynamic-resolution size without the capture
  // lock, shows the SR snapshot completed on the render queue and unread,
  // as the recorded or refused attempt would (since 10-28; until then it held
  // the frame before, one Present late). It must not move the gap watermark,
  // which revoked that snapshot and every other in flight, until a snapshot
  // recorded after it completed (Assassin's Creed Shadows 10-25:
  // completed_before_gap losses of 62-266 ms in FG-on windows, its FG
  // Presents racing its SR evaluates). DLSS-G inputs refused on its compute
  // list between the evaluates leave SR untouched as well.
  void nomination_in_progress(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    consumer_fixture consumer(gpu);
    texture_case first(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    // A render size no other case allocates: its copy needs new storage.
    texture_case resized(gpu, DXGI_FORMAT_R32_FLOAT, 4, D3D12_RESOURCE_FLAG_NONE, true, 1, 1, 52, 36);
    gpu.submit(); gpu.wait(); gpu.reset();
    // An ordinary (non-FG) Streamline source with its own id, so the case can
    // retire it (retire_source takes no source 0) and leave no owner behind.
    constexpr std::uint64_t epoch = 83, sr_source = 5;
    std::uint64_t sequence{}, present = 40;
    capture::record_diagnostic diagnostic;
    const auto sr_input = [&](const texture_case &image) {
      auto value = image.input;
      value.provider = sunshine_scene_depth::provider_kind::streamline;
      value.epoch = epoch; value.source_id = sr_source; value.viewport = 0; value.sequence = ++sequence; value.tick = fixture_clock().now();
      value.valid_until = sunshine_scene_depth::lifetime::until_evaluation; value.force_snapshot = false;
      value.source_present_generation = capture::source_present_generation(value.source);
      return value;
    };
    const auto evaluate = [&](const texture_case &image) {
      const auto ticket = capture::nominate_evaluation(native(gpu.list.Get()), sr_input(image), UINT64_MAX, &diagnostic);
      require(ticket && diagnostic.result == capture::status::recorded, "an SR evaluation's copy was not recorded");
      capture::finish(ticket, true);
      return ticket;
    };
    // DLSS-G's input on its compute list with no state recorded there: refused
    // (missing_state) between the SR evaluates.
    D3D12_COMMAND_QUEUE_DESC compute_desc{}; compute_desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    ComPtr<ID3D12CommandAllocator> compute_allocator, compute_spare;
    ComPtr<ID3D12GraphicsCommandList> compute_list;
    check(gpu.device->CreateCommandAllocator(compute_desc.Type, IID_PPV_ARGS(&compute_allocator)), "DLSS-G refusal allocator");
    check(gpu.device->CreateCommandAllocator(compute_desc.Type, IID_PPV_ARGS(&compute_spare)), "DLSS-G refusal spare allocator");
    check(gpu.device->CreateCommandList(0, compute_desc.Type, compute_allocator.Get(), nullptr, IID_PPV_ARGS(&compute_list)),
      "DLSS-G refusal list");
    created(compute_list.Get());
    capture::observe_command(native(compute_list.Get())); capture::poll();
    check(close_list(compute_list.Get()), "DLSS-G refusal list initial close");
    check(compute_spare->Reset(), "DLSS-G refusal allocator reset");
    check(reset_list(compute_list.Get(), compute_spare.Get()), "DLSS-G refusal recording reset");
    capture::poll();
    const auto refuse_dlssg = [&] {
      auto value = first.input;
      value.provider = sunshine_scene_depth::provider_kind::streamline;
      value.epoch = epoch; value.sequence = ++sequence; value.tick = fixture_clock().now(); value.viewport = 0;
      value.frame_generation_input = true;
      value.source_id = sunshine_scene_depth::encode_source_id(sunshine_scene_depth::fg_depth_key(0));
      sunshine_api_contract::apply(sunshine_api_contract::ngx::frame_generation_input, value);
      value.at_tag_call = true; value.pixels_required = true;
      value.source_present_generation = capture::source_present_generation(value.source);
      capture::record_diagnostic refused;
      const auto ticket = capture::nominate(native(compute_list.Get()), value, &refused);
      if (ticket) capture::finish(ticket, false);
      require(!ticket && refused.result == capture::status::missing_state,
        "a DLSS-G input with no state on its compute list was not refused");
    };
    // Frame 1 is shown, establishing SR on the presenting queue; frame 2
    // completes on the render queue unread.
    const auto shown = evaluate(first);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::packet packet;
    capture::capture_diagnostic acquired;
    require(capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == shown, "the first SR frame was not readable on the presenting queue");
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R32_FLOAT);
    require(capture::copy_current(native(consumer.list.Get()), packet, native(target.Get()),
      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "the first SR frame's consumer copy failed");
    capture::complete_frame(packet, present);
    consumer.submit(); consumer.wait(); consumer.reset();
    packet = {};
    refuse_dlssg();
    const auto in_flight = evaluate(first);
    gpu.submit(); gpu.wait(); gpu.reset();
    refuse_dlssg();
    // Frame 3 at a new render size: a Present lands while its copy allocates.
    // Frame 2, completed and unread, stands in there; the Present shows it
    // (complete_frame).
    struct context {
      fixture *gpu{};
      std::uint64_t present{};
      capture::capture_diagnostic acquired;
      bool pixels{}, ran{};
    } race{&gpu, ++present};
    const auto during_allocation = [](void *value) {
      auto &state = *static_cast<context *>(value);
      capture::packet seen;
      capture::acquire(native(state.gpu->foreign_queue.Get()), state.present, seen, &state.acquired);
      state.pixels = seen.pixel_ready; state.ran = true;
      if (seen.pixel_ready) capture::complete_frame(seen, state.present);
    };
    capture::testing::set_allocation_hook(during_allocation, &race);
    const auto resized_ticket = evaluate(resized);
    capture::testing::set_allocation_hook(nullptr, nullptr);
    require(race.ran && race.pixels && race.acquired.capture_id == in_flight &&
        race.acquired.selection == capture::selection_reason::completed_snapshot && race.acquired.pending_frame,
      "a Present during an SR nomination in progress did not show the SR frame completed before it");
    refuse_dlssg();
    // Frame 3 still recording: frame 2 was shown, so the next Present holds.
    capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired);
    require(!packet.pixel_ready && acquired.selection == capture::selection_reason::completed_already_consumed &&
        acquired.consumed_completed_capture == in_flight,
      "the SR frame shown at the Present that raced its successor's nomination was not held as consumed");
    packet = {};
    // Frame 3, once its recording completed and was reset, is shown in turn.
    gpu.submit(); gpu.wait(); gpu.reset();
    require(capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == resized_ticket, "the resized SR frame was not readable after its nomination");
    packet = {};
    // A missing frame (10-28): frame 4 completes on the render queue unread,
    // then frame 5's evaluation is refused before its copy existed (a tag
    // whose state cannot be proven); frame 6 completes unread, then frame 7's
    // SDK call fails. Each completed frame stands in at the next Present
    // (completed_snapshot). Until 10-28 each refusal moved the gap watermark,
    // so the Present held the older frame and the next one found the
    // completed frame completed_before_gap.
    const auto stands_in = [&](std::uint64_t expected, const char *failure) {
      require(capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired) && packet.pixel_ready &&
          packet.capture_id == expected && acquired.selection == capture::selection_reason::completed_snapshot, failure);
      require(capture::copy_current(native(consumer.list.Get()), packet, native(target.Get()),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "a standing-in SR frame's consumer copy failed");
      capture::complete_frame(packet, present);
      consumer.submit(); consumer.wait(); consumer.reset();
      packet = {};
    };
    const auto fourth = evaluate(first);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::begin_evaluation(epoch, ++sequence, 0, sunshine_scene_depth::provider_kind::streamline, sr_source);
    stands_in(fourth, "the SR frame completed before a refused evaluation did not stand in");
    const auto sixth = evaluate(first);
    gpu.submit(); gpu.wait(); gpu.reset();
    const auto failed = capture::nominate_evaluation(native(gpu.list.Get()), sr_input(first), UINT64_MAX, &diagnostic);
    require(failed && diagnostic.result == capture::status::recorded, "the failing SR evaluation's copy was not recorded");
    capture::finish(failed, false);
    stands_in(sixth, "the SR frame completed before a failed evaluation did not stand in");
    gpu.submit(); gpu.wait(); gpu.reset();
    check(close_list(compute_list.Get()), "DLSS-G refusal list close");
    destroyed(compute_list.Get());
    capture::command_destroyed(native(compute_list.Get()));
    capture::retire_source(sunshine_scene_depth::provider_kind::streamline, epoch, sr_source);
    capture::command_destroyed(native(consumer.list.Get()));
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS SR nomination in progress: a Present during an SR copy's storage allocation showed the SR frame "
      "completed on the render queue before it, the next Present held that frame and the resized frame "
      "followed; DLSS-G inputs refused on their compute list between the evaluates changed nothing; the SR frame "
      "completed before a refused or failed evaluation stood in at the next Present%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // An NGX evaluation is a nomination in progress from its begin: its hook
  // begins the evaluation, then reads its parameters, runs its calibration
  // probe, asks whether FG owns depth and retains its source before it
  // nominates (ngx_depth_source.cpp). Begun with begin_evaluation, a Present
  // on another thread in that window read the attempt as refused and moved
  // the gap watermark, revoking the NGX snapshot completed on the render
  // queue but not yet read (completed_before_gap). Begun as an
  // evaluation_nomination, that snapshot stands in at once (since 10-28;
  // until then the Present held, and it stood in one Present late).
  // A hook that returns without nominating (missing parameters, FG owning
  // depth) ends the nomination at its scope's end. Its refused attempt is a
  // missing frame (10-28): it moves no gap, and the frame completed before
  // it stands in at the next Present; until 10-28 it moved the gap and that
  // frame was never shown.
  void ngx_nomination_in_progress(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    consumer_fixture consumer(gpu);
    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    gpu.submit(); gpu.wait(); gpu.reset();
    auto input = depth.input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = 84; input.source_id = 97; input.viewport = 0;
    input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
    input.source_present_generation = capture::source_present_generation(input.source);
    input.native_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.proof = sunshine_scene_depth::state_proof::sdk_contract;
    std::uint64_t sequence{}, present = 60;
    capture::record_diagnostic diagnostic;
    const auto begin = [&](capture::evaluation_nomination &nominating) {
      input.sequence = ++sequence; input.tick = fixture_clock().now();
      nominating.begin(input.epoch, input.sequence, input.viewport, input.provider, input.source_id);
    };
    const auto nominate = [&](capture::evaluation_nomination &nominating) {
      const auto ticket = capture::nominate(native(gpu.list.Get()), input, &diagnostic);
      nominating.end();
      require(ticket && diagnostic.result == capture::status::recorded, "an NGX evaluation's copy was not recorded");
      capture::finish(ticket, true);
      return ticket;
    };
    const auto evaluate = [&] {
      capture::evaluation_nomination nominating;
      begin(nominating);
      return nominate(nominating);
    };
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R32_FLOAT);
    capture::packet packet;
    capture::capture_diagnostic acquired;
    const auto show = [&](std::uint64_t expected, capture::selection_reason selection, const char *failure) {
      require(capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired) && packet.pixel_ready &&
          packet.capture_id == expected && acquired.selection == selection, failure);
      require(capture::copy_current(native(consumer.list.Get()), packet, native(target.Get()),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "an NGX frame's consumer copy failed");
      capture::complete_frame(packet, present);
      consumer.submit(); consumer.wait(); consumer.reset();
      packet = {};
    };
    // Frame 1 is shown, establishing NGX on the presenting queue; frame 2
    // completes on the render queue unread.
    const auto shown = evaluate();
    gpu.submit(); gpu.wait(); gpu.reset();
    show(shown, capture::selection_reason::current_capture, "the first NGX frame was not readable on the presenting queue");
    const auto in_flight = evaluate();
    gpu.submit(); gpu.wait(); gpu.reset();
    // Frame 3 begins; a Present lands while its hook reads its parameters:
    // frame 2, completed and unread, stands in there (since 10-28; until
    // then it held frame 1, one Present late).
    std::uint64_t third{};
    {
      capture::evaluation_nomination nominating;
      begin(nominating);
      show(in_flight, capture::selection_reason::completed_snapshot,
        "a Present between an NGX evaluation's begin and its nomination did not show the frame completed before it");
      third = nominate(nominating);
    }
    // Frame 3 still recording: frame 2 was shown, so the next Present holds.
    capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired);
    require(!packet.pixel_ready && acquired.selection == capture::selection_reason::completed_already_consumed &&
        acquired.consumed_completed_capture == in_flight,
      "the NGX frame shown at the Present that raced its successor's begin was not held as consumed");
    packet = {};
    gpu.submit(); gpu.wait(); gpu.reset();
    show(third, capture::selection_reason::current_capture, "the third NGX frame was not readable after its nomination");
    // Frame 4's hook returns before it nominates: frame 3 was shown, so
    // nothing stands in while it runs, and its refused attempt is then a
    // missing frame (10-28) with nothing to stand in either: it names its
    // frame (newest_sequence) without a capture.
    {
      capture::evaluation_nomination nominating;
      begin(nominating);
      capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired);
      require(acquired.result == capture::status::recorded && acquired.selection == capture::selection_reason::pending_nomination,
        "a Present during an NGX hook that later refused did not hold as pending");
      packet = {};
    }
    capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired);
    require(!packet.pixel_ready && acquired.result == capture::status::unavailable &&
        acquired.selection == capture::selection_reason::no_current_nomination && acquired.newest_sequence == sequence,
      "an NGX evaluation that returned without nominating stayed in progress after its hook");
    packet = {};
    // Frame 5 completes on the render queue unread; frame 6's hook returns
    // without nominating. Frame 5 stands in at the next Present.
    const auto fifth = evaluate();
    gpu.submit(); gpu.wait(); gpu.reset();
    {
      capture::evaluation_nomination nominating;
      begin(nominating);
    }
    show(fifth, capture::selection_reason::completed_snapshot,
      "the NGX frame completed before a hook that returned without nominating did not stand in");
    capture::retire_source(input.provider, input.epoch, input.source_id);
    capture::command_destroyed(native(consumer.list.Get()));
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS NGX nomination in progress: a Present between an NGX evaluation's begin and its nomination showed "
      "the NGX frame completed on the render queue before it, the next Present held that frame and the next frame "
      "followed; a hook that returned without nominating held while it ran (its predecessor shown) and its refused "
      "attempt then read as a missing frame, and "
      "the frame completed before such a hook stood in at the next Present%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // NGX and Streamline evaluate on any non-copy queue (the matrix's S22 and
  // N7), so an input is copied on its evaluation's COMPUTE list too, from a
  // state that list may name, into storage resting in COMMON. The compute
  // queue, never reported, takes a place and a fence at its first submission
  // of such a copy; a direct consumer reads the copy once that recording was
  // reset and the fence passed. A state only a direct list may name is
  // refused for its state (S22b), never for the list type. The debug layer
  // checks every barrier.
  void compute_list_capture(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    consumer_fixture consumer(gpu);
    D3D12_COMMAND_QUEUE_DESC queue_desc{}; queue_desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    ComPtr<ID3D12CommandQueue> compute;
    ComPtr<ID3D12CommandAllocator> allocator, spare;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> done;
    check(gpu.device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&compute)), "evaluation compute queue");
    check(gpu.device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&allocator)), "evaluation compute allocator");
    check(gpu.device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&spare)), "evaluation compute spare allocator");
    check(gpu.device->CreateCommandList(0, queue_desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "evaluation compute list");
    check(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)), "evaluation compute fence");
    std::uint64_t completion{};
    created(list.Get());
    capture::observe_command(native(list.Get())); capture::poll();
    const auto reset_compute = [&] {
      check(spare->Reset(), "evaluation compute allocator reset");
      check(reset_list(list.Get(), spare.Get()), "evaluation compute recording reset");
      std::swap(allocator, spare); capture::poll();
    };
    const auto run_compute = [&] {
      check(close_list(list.Get()), "evaluation compute close");
      execute(compute.Get(), list.Get());
      check(compute->Signal(done.Get(), ++completion), "evaluation compute signal");
      HANDLE event = CreateEventW(nullptr, false, false, nullptr); require(event != nullptr, "evaluation compute event");
      const auto hr = done->SetEventOnCompletion(completion, event);
      const auto outcome = SUCCEEDED(hr) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
      CloseHandle(event); require(outcome == WAIT_OBJECT_0, "evaluation compute completion timeout");
    };
    check(close_list(list.Get()), "evaluation compute initial close");
    reset_compute();

    // The input reaches NON_PIXEL_SHADER_RESOURCE on the game's direct queue.
    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    gpu.submit(); gpu.wait(); gpu.reset();
    auto input = depth.input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = 75; input.source_id = 93; input.viewport = 0;
    input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
    input.source_present_generation = capture::source_present_generation(input.source);
    std::uint64_t sequence{}, present = 20;
    capture::record_diagnostic diagnostic;
    const auto nominate = [&](sunshine_scene_depth::state_proof proof, std::uint32_t state) {
      auto value = input;
      value.proof = proof; value.native_state = state; value.sequence = ++sequence; value.tick = fixture_clock().now();
      return capture::nominate_evaluation(native(list.Get()), value, UINT64_MAX, &diagnostic);
    };

    // A declared pixel-shader state belongs to the direct queue (S22b).
    const auto direct_only = nominate(sunshine_scene_depth::state_proof::declared,
      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (direct_only) capture::finish(direct_only, false);
    require(diagnostic.result == capture::status::unsupported_state && diagnostic.stage == capture::record_stage::unsupported_state &&
        diagnostic.command_type == D3D12_COMMAND_LIST_TYPE_COMPUTE,
      "a compute list's copy from a state only a direct list may name was not refused for its state");
    // An input proven only by an observation has none on this list.
    const auto unobserved = nominate(sunshine_scene_depth::state_proof::observed_nonzero, UINT32_MAX);
    if (unobserved) capture::finish(unobserved, false);
    require(diagnostic.result == capture::status::missing_state && diagnostic.command_type == D3D12_COMMAND_LIST_TYPE_COMPUTE,
      "an input with no state recorded on its compute list was not refused for its state");
    // NGX's SDK contract names NON_PIXEL_SHADER_RESOURCE, which a compute list
    // may name (N7).
    const auto ticket = nominate(sunshine_scene_depth::state_proof::sdk_contract, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    require(ticket && diagnostic.result == capture::status::recorded && !diagnostic.observed &&
        diagnostic.copy_state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE && diagnostic.used_contract_state &&
        diagnostic.command_type == D3D12_COMMAND_LIST_TYPE_COMPUTE,
      "NGX contract-state depth was not copied on its compute list");
    capture::finish(ticket, true);
    run_compute();

    // The closed recording may legally run again, so its own snapshot is
    // not readable elsewhere; its copy-out on the compute queue is, once
    // complete (U-C1b: a COMPUTE list's copy always takes copy-out storage;
    // until 10-27 only once its recording was reset).
    capture::packet packet;
    capture::capture_diagnostic acquired;
    require(capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired) && packet.pixel_ready &&
        acquired.capture_id == ticket && acquired.submitted && !acquired.producer_recording_retired &&
        acquired.queue == native(compute.Get()),
      "the compute queue took no fence at its copy's submission, or its first copy-out was unreadable before its Reset");
    reset_compute();
    packet = {};
    require(capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == ticket && packet.producer_queue == native(compute.Get()),
      "a reset compute recording's completed copy was not readable on the direct consumer queue");
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R32_FLOAT);
    readback actual(gpu, target.Get());
    require(capture::copy_current(native(consumer.list.Get()), packet, native(target.Get()),
      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "the direct consumer could not copy the compute queue's copy");
    actual.record(consumer.list.Get(), target.Get());
    capture::complete_frame(packet, present);
    consumer.submit(); consumer.wait(); consumer.reset();
    actual.verify(depth.width, depth.height, depth.bpp);
    packet = {};

    // A state observed on the compute list wins over the contract (S22).
    transition(list.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
      D3D12_RESOURCE_STATE_COPY_SOURCE);
    const auto observed = nominate(sunshine_scene_depth::state_proof::sdk_contract, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    require(observed && diagnostic.result == capture::status::recorded && diagnostic.observed &&
        diagnostic.copy_state == D3D12_RESOURCE_STATE_COPY_SOURCE && diagnostic.used_observed_state,
      "a state observed on the compute list did not decide its copy");
    capture::finish(observed, true);
    transition(list.Get(), depth.source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    run_compute();
    reset_compute();
    capture::retire_source(input.provider, input.epoch, input.source_id);
    destroyed(list.Get());
    capture::command_destroyed(native(list.Get()));
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS compute-list copies (S22, N7): NGX's contract state copied on the evaluation's compute list with exact "
      "bytes, an observed state winning there; a direct-only declared state refused for its state, an unobserved input "
      "for its missing state; the compute queue took its fence at submission; readable on the direct queue only after its "
      "recording was reset%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // Queues ReShade reports though no copy is ever submitted on them, alive
  // while the compute-list captures run: Assassin's Creed Shadows (10-25)
  // created five DIRECT queues before its presenting queue, then COMPUTE
  // queues, and every place was taken before DLSS-G's COMPUTE queue
  // submitted its first copy (5426 DLSSG.Depth and 10381 UI inputs refused
  // as capacity). DLSS-G's queue must still take a place, so its depth and
  // UI copies are read (compute_list_capture, dlssg_compute_list_capture).
  struct queue_crowd {
    std::vector<ComPtr<ID3D12CommandQueue>> queues;
    explicit queue_crowd(fixture &gpu) {
      for (const auto type : {D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_TYPE_DIRECT,
             D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_TYPE_COPY,
             D3D12_COMMAND_LIST_TYPE_COPY, D3D12_COMMAND_LIST_TYPE_COMPUTE}) {
        D3D12_COMMAND_QUEUE_DESC desc{}; desc.Type = type;
        auto &queue = queues.emplace_back();
        check(gpu.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "reported idle queue");
        capture::observe_queue(native(queue.Get()));
      }
    }
    ~queue_crowd() {
      for (auto &queue : queues) capture::retire_queue(native(queue.Get()));
      capture::poll();
    }
  };

  // Queue places never run out. Reported queues destroyed and created again
  // give their places back; queues the capture owner places at a copy's
  // submission (a COMPUTE queue ReShade does not report and never retires),
  // more than the table holds, each still take one, the oldest idle places
  // being reclaimed; nothing is refused at the bound. Then the bound itself:
  // with every place busy a queue gets none and the bound is reported once,
  // and an idle place is reclaimed for it (queue_place_regression).
  void queue_churn(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    char report[384]{};
    capture::capacity_report(report, sizeof(report)); // Bounds earlier cases hit.
    D3D12_COMMAND_QUEUE_DESC direct_desc{}; direct_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    for (unsigned n = 0; n != 136; ++n) {
      ComPtr<ID3D12CommandQueue> queue;
      check(gpu.device->CreateCommandQueue(&direct_desc, IID_PPV_ARGS(&queue)), "reported short-lived direct queue");
      capture::observe_queue(native(queue.Get()));
      capture::retire_queue(native(queue.Get()));
    }
    D3D12_COMMAND_QUEUE_DESC queue_desc{}; queue_desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    ComPtr<ID3D12CommandAllocator> allocator, spare;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> done;
    check(gpu.device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&allocator)), "churn compute allocator");
    check(gpu.device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&spare)), "churn compute spare allocator");
    check(gpu.device->CreateCommandList(0, queue_desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "churn compute list");
    check(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)), "churn compute fence");
    std::uint64_t completion{};
    created(list.Get());
    capture::observe_command(native(list.Get())); capture::poll();
    const auto reset_compute = [&] {
      check(spare->Reset(), "churn compute allocator reset");
      check(reset_list(list.Get(), spare.Get()), "churn compute recording reset");
      std::swap(allocator, spare); capture::poll();
    };
    const auto run_compute = [&](ID3D12CommandQueue *queue) {
      check(close_list(list.Get()), "churn compute close");
      execute(queue, list.Get());
      check(queue->Signal(done.Get(), ++completion), "churn compute signal");
      HANDLE event = CreateEventW(nullptr, false, false, nullptr); require(event != nullptr, "churn compute event");
      const auto hr = done->SetEventOnCompletion(completion, event);
      const auto outcome = SUCCEEDED(hr) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
      CloseHandle(event); require(outcome == WAIT_OBJECT_0, "churn compute completion timeout");
    };
    check(close_list(list.Get()), "churn compute initial close");
    reset_compute();

    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    gpu.submit(); gpu.wait(); gpu.reset();
    auto input = depth.input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = 76; input.source_id = 94; input.viewport = 0;
    input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
    input.source_present_generation = capture::source_present_generation(input.source);
    std::uint64_t sequence{}, present{};
    capture::record_diagnostic diagnostic;
    for (unsigned n = 0; n != 72; ++n) {
      ComPtr<ID3D12CommandQueue> compute;
      check(gpu.device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&compute)), "unreported compute queue");
      // Each evaluation its own source, retired after it: no completed
      // snapshot of an earlier queue stands in for this one's copy.
      auto value = input;
      value.source_id = input.source_id + n;
      value.proof = sunshine_scene_depth::state_proof::sdk_contract;
      value.native_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      value.sequence = ++sequence; value.tick = fixture_clock().now();
      const auto ticket = capture::nominate_evaluation(native(list.Get()), value, UINT64_MAX, &diagnostic);
      require(ticket && diagnostic.result == capture::status::recorded, "a compute-list copy was refused while queues churned");
      capture::finish(ticket, true);
      run_compute(compute.Get());
      // Its newest game execution is recorded however many queues executed
      // before it (a deferred FG copy waits for one on its presenting queue;
      // the first 8 queues to execute once kept every record).
      require(capture::game_executions_on(native(compute.Get())) == capture::game_executions(),
        "a queue's newest game execution went unrecorded after many queues had executed");
      capture::packet packet;
      capture::capture_diagnostic acquired;
      capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired);
      require(acquired.capture_id == ticket && acquired.submitted && acquired.queue == native(compute.Get()),
        "a compute queue took no place at its copy's submission after many queues had taken one");
      packet = {};
      reset_compute();
      capture::retire_source(value.provider, value.epoch, value.source_id);
      if (n + 1 == 72) {
        // A retired queue's record goes with it.
        capture::retire_queue(native(compute.Get()));
        require(!capture::game_executions_on(native(compute.Get())), "a retired queue kept its newest game execution");
      }
    }
    require(!capture::capacity_report(report, sizeof(report)) || !std::strstr(report, "queue_places"),
      "queue places ran out while queues churned");
    destroyed(list.Get());
    capture::command_destroyed(native(list.Get()));
    capture::poll();
    // The bound itself, with stand-in places (white box).
    D3D12_COMMAND_QUEUE_DESC copy_desc{}; copy_desc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    ComPtr<ID3D12CommandQueue> filler, target;
    check(gpu.device->CreateCommandQueue(&copy_desc, IID_PPV_ARGS(&filler)), "stand-in queue");
    check(gpu.device->CreateCommandQueue(&direct_desc, IID_PPV_ARGS(&target)), "queue without a place");
    require(capture::testing::queue_place_regression(native(filler.Get()), native(target.Get())),
      "a full table of busy queue places admitted a queue, reported its bound other than once, or kept an idle place");
    gpu.check_debug_errors();
    std::printf("PASS queue places: 136 reported queues created and retired, then 72 unreported compute queues each placed "
      "at its copy's submission (idle places reclaimed) and each recording its newest game execution, nothing refused at "
      "the bound, a retired queue's record freed; at the bound with every place busy a queue got none and the bound was "
      "reported once, and an idle place was reclaimed for it%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  // DLSS-G evaluates on its own COMPUTE list, which its own compute queue
  // executes (Assassin's Creed Shadows 10-24: every DLSSG.Depth copy was
  // refused as command_type). Its input is copied on that list from a state
  // observed there that a compute list may use (N7), into storage resting in
  // COMMON; the compute queue takes a place and a fence at its first
  // submission of such a copy; a direct consumer reads the copy once that
  // recording was reset and the fence passed. Streamline's own FG tag input
  // is copied on a compute list as well (S22): no input is refused for its
  // list type. The debug layer checks every barrier.
  void dlssg_compute_list_capture(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    consumer_fixture consumer(gpu);
    D3D12_COMMAND_QUEUE_DESC queue_desc{}; queue_desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    ComPtr<ID3D12CommandQueue> compute;
    ComPtr<ID3D12CommandAllocator> allocator, spare;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> done;
    check(gpu.device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&compute)), "DLSS-G compute queue");
    check(gpu.device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&allocator)), "DLSS-G compute allocator");
    check(gpu.device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&spare)), "DLSS-G compute spare allocator");
    check(gpu.device->CreateCommandList(0, queue_desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "DLSS-G compute list");
    check(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)), "DLSS-G compute fence");
    std::uint64_t completion{};
    created(list.Get());
    capture::observe_command(native(list.Get())); capture::poll();
    const auto reset_compute = [&] {
      check(spare->Reset(), "DLSS-G compute allocator reset");
      check(reset_list(list.Get(), spare.Get()), "DLSS-G compute recording reset");
      std::swap(allocator, spare); capture::poll();
    };
    const auto run_compute = [&] {
      check(close_list(list.Get()), "DLSS-G compute close");
      execute(compute.Get(), list.Get());
      check(compute->Signal(done.Get(), ++completion), "DLSS-G compute signal");
      HANDLE event = CreateEventW(nullptr, false, false, nullptr); require(event != nullptr, "DLSS-G compute event");
      const auto hr = done->SetEventOnCompletion(completion, event);
      const auto outcome = SUCCEEDED(hr) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
      CloseHandle(event); require(outcome == WAIT_OBJECT_0, "DLSS-G compute completion timeout");
    };
    check(close_list(list.Get()), "DLSS-G compute initial close");
    reset_compute();

    // The game's depth-stencil depth, cleared to a known value and left in
    // COPY_SOURCE on the game's direct queue.
    D3D12_RESOURCE_DESC desc{}; desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 64; desc.Height = 48; desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R32_TYPELESS; desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE clear{}; clear.Format = DXGI_FORMAT_D32_FLOAT; clear.DepthStencil.Depth = 0.25f;
    const auto properties = heap(D3D12_HEAP_TYPE_DEFAULT);
    ComPtr<ID3D12Resource> depth;
    check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
      &clear, IID_PPV_ARGS(&depth)), "DLSS-G depth-stencil depth");
    ComPtr<ID3D12DescriptorHeap> views;
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{}; heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV; heap_desc.NumDescriptors = 1;
    check(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views)), "DLSS-G depth view heap");
    D3D12_DEPTH_STENCIL_VIEW_DESC view{}; view.Format = DXGI_FORMAT_D32_FLOAT; view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    gpu.device->CreateDepthStencilView(depth.Get(), &view, views->GetCPUDescriptorHandleForHeapStart());
    auto source = capture::retain_source(native(depth.Get()));
    require(bool(source), "retain DLSS-G depth");
    gpu.list->ClearDepthStencilView(views->GetCPUDescriptorHandleForHeapStart(), D3D12_CLEAR_FLAG_DEPTH, 0.25f, 0, 0, nullptr);
    transition(gpu.list.Get(), depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.submit(); gpu.wait(); gpu.reset();

    // DLSS-G's input as observe_frame_generation_inputs builds it.
    constexpr std::uint64_t epoch = 81;
    const auto source_id = sunshine_scene_depth::encode_source_id(sunshine_scene_depth::fg_depth_key(0));
    std::uint64_t sequence = 900, present = 900;
    const auto dlssg_input = [&] {
      capture::input input;
      input.provider = sunshine_scene_depth::provider_kind::streamline;
      input.epoch = epoch; input.sequence = ++sequence; input.tick = fixture_clock().now(); input.viewport = 0;
      input.frame_generation_input = true; input.source_id = source_id;
      input.projection.encoding = sunshine_scene_depth::depth_encoding::device;
      input.resource.native = native(depth.Get()); input.resource.area = {0, 0, 64, 48};
      input.resource.kind = sunshine_scene_depth::resource_kind::raw_depth;
      sunshine_api_contract::apply(sunshine_api_contract::ngx::frame_generation_input, input);
      input.at_tag_call = true; input.pixels_required = true;
      input.source = source; input.source_present_generation = capture::source_present_generation(source);
      return input;
    };
    capture::record_diagnostic diagnostic;
    const auto evaluate = [&](const capture::input &input) {
      capture::begin_evaluation(input.epoch, input.sequence, input.viewport, input.provider, input.source_id, 0);
      return capture::nominate(native(list.Get()), input, &diagnostic);
    };

    // No state recorded on the compute list: refused for its state, as on a
    // direct list (N4), never for the list type.
    auto unobserved = evaluate(dlssg_input());
    if (unobserved) capture::finish(unobserved, false);
    require(!unobserved && diagnostic.result == capture::status::missing_state &&
        diagnostic.stage == capture::record_stage::missing_state && diagnostic.command_type == D3D12_COMMAND_LIST_TYPE_COMPUTE,
      "DLSS-G depth without a state recorded on its compute list was not refused for its state");
    // DLSS-G's list puts its input in its evaluation state there.
    transition(list.Get(), depth.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // Streamline's own FG tag input there (a tag call's: its pixels are not
    // required) is copied like DLSS-G's (S22), never refused for the list.
    auto streamline = dlssg_input(); streamline.pixels_required = false;
    const auto tag_copy = evaluate(streamline);
    require(tag_copy && diagnostic.result == capture::status::recorded && diagnostic.used_observed_state &&
        diagnostic.command_type == D3D12_COMMAND_LIST_TYPE_COMPUTE,
      "a Streamline FG tag input on a compute list was not copied there");
    capture::finish(tag_copy, true);
    const auto ticket = evaluate(dlssg_input());
    require(ticket && diagnostic.result == capture::status::recorded && diagnostic.observed &&
        diagnostic.copy_state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE && diagnostic.used_observed_state,
      "DLSS-G depth observed in NON_PIXEL_SHADER_RESOURCE on its compute list was not copied there");
    capture::finish(ticket, true);
    transition(list.Get(), depth.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    run_compute();

    // The closed recording may legally run again, so its own snapshot is
    // not readable elsewhere; its copy-out on the compute queue is, once
    // complete (U-C1b; until 10-27 only once its recording was reset).
    capture::packet packet;
    capture::capture_diagnostic acquired;
    require(capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired) && packet.pixel_ready &&
        acquired.capture_id == ticket && acquired.submitted && !acquired.producer_recording_retired &&
        acquired.queue == native(compute.Get()),
      "the compute queue took no fence at its copy's submission, or DLSS-G's first copy-out was unreadable before its Reset");
    reset_compute();
    packet = {};
    require(capture::acquire(native(gpu.foreign_queue.Get()), ++present, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == ticket && packet.metadata.frame_generation_input && packet.producer_queue == native(compute.Get()),
      "a reset compute recording's completed DLSS-G copy was not readable on the direct consumer queue");
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R32_FLOAT);
    readback actual(gpu, target.Get());
    require(capture::copy_current(native(consumer.list.Get()), packet, native(target.Get()),
      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "the direct consumer could not copy the compute queue's DLSS-G copy");
    actual.record(consumer.list.Get(), target.Get());
    capture::complete_frame(packet, present);
    consumer.submit(); consumer.wait(); consumer.reset();
    {
      unsigned char *mapped{}; check(actual.bytes->Map(0, nullptr, reinterpret_cast<void **>(&mapped)), "DLSS-G readback map");
      bool exact = true;
      for (unsigned y = 0; y != 48; ++y) for (unsigned x = 0; x != 64; ++x) {
        float value{}; std::memcpy(&value, mapped + y * actual.footprint.Footprint.RowPitch + x * 4, 4);
        exact &= value == 0.25f;
      }
      D3D12_RANGE no_write{}; actual.bytes->Unmap(0, &no_write);
      require(exact, "the compute list's DLSS-G copy lost the cleared depth");
    }
    packet = {};

    // DLSS-G's UI input (DLSSG.HUDLess) on its compute list: a local
    // snapshot (auxiliary storage rests in COMMON), read on the direct queue
    // once the compute recording was reset.
    texture_case color(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    transition(gpu.list.Get(), color.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
      D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.submit(); gpu.wait(); gpu.reset();
    auto ui = color.input;
    ui.provider = sunshine_scene_depth::provider_kind::streamline;
    ui.epoch = epoch; ui.sequence = ++sequence; ui.tick = fixture_clock().now(); ui.viewport = 0;
    ui.source_id = source_id; ui.frame_generation_input = true;
    sunshine_api_contract::apply(sunshine_api_contract::ngx::frame_generation_input, ui);
    ui.force_snapshot = true; ui.at_tag_call = true;
    ui.source_present_generation = capture::source_present_generation(ui.source);
    ui.resource.width = color.width; ui.resource.height = color.height;
    transition(list.Get(), color.source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    auto snapshot = capture::record_local_texture(native(list.Get()), ui, &diagnostic, capture::auxiliary_state_policy(ui));
    require(snapshot && diagnostic.result == capture::status::recorded && diagnostic.used_observed_state &&
        diagnostic.copy_state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
      "DLSS-G's UI input observed on its compute list was not copied there");
    capture::finish_diagnostic_texture(snapshot, true);
    transition(list.Get(), color.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    run_compute();
    capture::diagnostic_texture pixels;
    require(capture::acquire_local_texture(snapshot, native(gpu.foreign_queue.Get()), pixels) == capture::status::submitted,
      "a still-closed compute recording's UI snapshot was readable");
    reset_compute();
    require(capture::acquire_local_texture(snapshot, native(gpu.foreign_queue.Get()), pixels) == capture::status::ready &&
        pixels.producer_queue == native(compute.Get()),
      "a reset compute recording's DLSS-G UI snapshot was not readable on the direct queue");
    auto ui_target = destination(gpu.device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
    readback ui_actual(gpu, ui_target.Get());
    require(capture::copy_local_texture(native(consumer.list.Get()), native(gpu.foreign_queue.Get()), snapshot,
        native(ui_target.Get()), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
      "the direct consumer could not copy the compute queue's DLSS-G UI snapshot");
    ui_actual.record(consumer.list.Get(), ui_target.Get());
    consumer.submit(); consumer.wait(); consumer.reset();
    ui_actual.verify(color.width, color.height, 4);
    pixels = {};
    capture::release_diagnostic_texture(snapshot); snapshot = {};
    capture::retire_source(sunshine_scene_depth::provider_kind::streamline, epoch, source_id);
    destroyed(list.Get());
    capture::command_destroyed(native(list.Get()));
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS DLSS-G compute list: depth-stencil depth observed in NON_PIXEL_SHADER_RESOURCE on DLSS-G's own compute list "
      "copied there with exact bytes; unobserved refused for its state; a Streamline FG tag input copied there too; the "
      "compute queue took its fence at submission; readable on the direct queue only after its recording was reset; its UI input likewise as a "
      "local snapshot with exact bytes%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  void observed_recording_color_capture(fixture &gpu, DXGI_FORMAT format, bool shared,
      D3D12_RESOURCE_STATES observed_state = D3D12_RESOURCE_STATE_RENDER_TARGET,
      DXGI_FORMAT snapshot_format = DXGI_FORMAT_UNKNOWN,
      D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
      bool frame_generation = true,
      D3D12_RESOURCE_STATES declared_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
    if (snapshot_format == DXGI_FORMAT_UNKNOWN) snapshot_format = format;
    consumer_fixture consumer(gpu);
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    constexpr auto policy = capture::texture_state_policy::prefer_observed_recording;
    const auto rt = observed_state;
    texture_case image(gpu, format, format == DXGI_FORMAT_R8_UNORM ? 1 : 4, flags);
    auto input = image.input; input.frame_generation_input = frame_generation; input.native_state = declared_state;
    transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rt);
    capture::record_diagnostic diagnostic;
    const auto strict_rejection = [&] {
      require(diagnostic.result == capture::status::conflicting_state &&
        diagnostic.stage == capture::record_stage::conflicting_state && diagnostic.observed && !diagnostic.blocked &&
        diagnostic.native_state == declared_state && diagnostic.observed_state == rt && diagnostic.recording_cookie &&
        !diagnostic.copy_state_known && !diagnostic.used_observed_state,
        "strict capture changed admission or lost declared/observed state evidence");
    };
    require(!capture::record_diagnostic_texture(native(gpu.list.Get()), input, &diagnostic),
      "optional shared diagnostic accepted conflicting tag state"); strict_rejection();
    require(!capture::record_local_texture(native(gpu.list.Get()), input, &diagnostic),
      "default local capture accepted conflicting tag state"); strict_rejection();

    // Both storage lifetimes use the same synchronous Streamline input policy;
    // FG status is not part of the resource-state proof.
    const auto reject_role = [&](const capture::input &wrong) {
      require(!auxiliary_snapshot(gpu, shared, wrong, &diagnostic, policy) &&
        diagnostic.result == capture::status::malformed && diagnostic.stage == capture::record_stage::malformed_input &&
        !diagnostic.copy_state_known, "observed-recording policy accepted a different capture role");
    };
    auto wrong = input; wrong.provider = sunshine_scene_depth::provider_kind::ngx; reject_role(wrong);
    wrong = input; wrong.force_snapshot = false; reject_role(wrong);
    for (const auto lifetime : {sunshine_scene_depth::lifetime::until_present,
        sunshine_scene_depth::lifetime::until_evaluation, sunshine_scene_depth::lifetime::unsupported}) {
      wrong = input; wrong.valid_until = lifetime; reject_role(wrong);
    }
    require(!auxiliary_snapshot(gpu, shared, input, &diagnostic,
      static_cast<capture::texture_state_policy>(99)) && diagnostic.result == capture::status::malformed,
      "unknown auxiliary state policy silently selected a fallback");

    // Ordinary depth still requires its source contract to agree with evidence.
    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    auto depth_input = depth.input; depth_input.epoch = 1; depth_input.sequence = 1; depth_input.native_state = declared_state;
    require(!capture::record(native(gpu.list.Get()), depth_input, &diagnostic) &&
      diagnostic.result == capture::status::conflicting_state && !diagnostic.copy_state_known,
      "ordinary depth admission was weakened by the auxiliary color policy");

    const auto record = [&] {
      auto ticket = auxiliary_snapshot(gpu, shared, input, &diagnostic, policy);
      require(bool(ticket) && diagnostic.result == capture::status::recorded && diagnostic.copy_state_known &&
        diagnostic.used_observed_state && diagnostic.copy_state == rt && diagnostic.native_state == declared_state &&
        diagnostic.observed && diagnostic.observed_state == rt && !diagnostic.blocked && diagnostic.recording_cookie &&
        diagnostic.format == unsigned(format) && diagnostic.flags == unsigned(flags),
        "auxiliary policy did not preserve observed state, original format and declared-state provenance");
      capture::finish_diagnostic_texture(ticket, true); return ticket;
    };
    auto original = record();
    // This real write requires capture to restore its observed input state.
    transition(gpu.list.Get(), image.source.Get(), rt, D3D12_RESOURCE_STATE_COPY_DEST);
    image.copy(gpu, 1);
    transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, rt);
    auto changed = record();
    auto correct = input; correct.native_state = rt;
    auto strict_after = auxiliary_snapshot(gpu, shared, correct, &diagnostic, capture::texture_state_policy::source_contract);
    require(bool(strict_after) && diagnostic.copy_state_known && diagnostic.copy_state == rt &&
      !diagnostic.used_observed_state, "auxiliary override changed later declared-state admission");
    capture::finish_diagnostic_texture(strict_after, true);
    // An undeclared state (UINT_MAX) under the strict policy is no claim: the
    // recording's observation supplies it.
    auto undeclared = input; undeclared.native_state = UINT32_MAX;
    undeclared.proof = sunshine_scene_depth::state_proof::unavailable;
    auto observed_after = auxiliary_snapshot(gpu, shared, undeclared, &diagnostic, capture::texture_state_policy::source_contract);
    require(bool(observed_after) && diagnostic.copy_state_known && diagnostic.copy_state == rt &&
      diagnostic.used_observed_state && diagnostic.native_state == UINT32_MAX,
      "an undeclared state was not taken from this recording's observation");
    capture::finish_diagnostic_texture(observed_after, true);
    gpu.submit(); gpu.wait(); gpu.reset();

    auto first_target = destination(gpu.device.Get(), snapshot_format);
    auto next_target = destination(gpu.device.Get(), snapshot_format);
    readback first_bytes(gpu, first_target.Get()), next_bytes(gpu, next_target.Get());
    ComPtr<ID3D11Texture2D> host_lease;
    capture::diagnostic_texture host_snapshot;
    std::weak_ptr<const capture::texture_reference> host_storage;
    const auto read = [&](const capture::diagnostic_ticket &ticket, ID3D12Resource *target, readback &bytes, unsigned version) {
      capture::diagnostic_texture pixels;
      require(capture::acquire_diagnostic_texture(ticket, pixels) == capture::status::ready &&
          bool(pixels.shared_handle) == shared && pixels.format == unsigned(snapshot_format),
        "observed-state auxiliary copy lost its storage lifetime or typed format");
      if (shared) {
        image.verify_host(gpu, pixels, version, nullptr, snapshot_format);
        if (!version) {
          host_snapshot = pixels;
          host_storage = pixels.ownership;
          check(gpu.host1->OpenSharedResource1(reinterpret_cast<HANDLE>(pixels.shared_handle), IID_PPV_ARGS(&host_lease)),
            "retain observed-state shared host snapshot");
        }
      }
      require(capture::copy_diagnostic_texture(native(consumer.list.Get()), native(gpu.foreign_queue.Get()),
        ticket, native(target), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "observed-state auxiliary readback copy failed");
      bytes.record(consumer.list.Get(), target);
    };
    read(original, first_target.Get(), first_bytes, 0); read(changed, next_target.Get(), next_bytes, 1);
    consumer.submit(); consumer.wait(); consumer.reset();
    first_bytes.verify(image.width, image.height, image.bpp, 0);
    next_bytes.verify(image.width, image.height, image.bpp, 1);
    capture::release_diagnostic_texture(original); capture::release_diagnostic_texture(changed);
    capture::release_diagnostic_texture(strict_after); capture::release_diagnostic_texture(observed_after);
    original = {}; changed = {}; strict_after = {}; observed_after = {}; capture::poll();
    host_snapshot.ownership = {};
    capture::poll(); capture::testing::settle_storage_releases(); // Released on a pool thread.
    if (shared) {
      require(host_storage.expired(), "shared observed-state storage retained an add-on lease after host acknowledgement");
      image.verify_host(gpu, host_snapshot, 0, host_lease.Get(), snapshot_format);
    }

    // An observation-required proof must still reject after Reset. The
    // explicit-declaration compatibility path is tested separately in UAV.
    const auto reject_state = [&](capture::status result, capture::record_stage stage) {
      require(!auxiliary_snapshot(gpu, shared, input, &diagnostic, policy) &&
        diagnostic.result == result && diagnostic.stage == stage && !diagnostic.copy_state_known &&
        !diagnostic.used_observed_state, "observed-recording state guard admitted missing or unsafe evidence");
    };
    input.proof = sunshine_scene_depth::state_proof::observed_nonzero;
    reject_state(capture::status::missing_state, capture::record_stage::missing_state);
    require(!diagnostic.observed, "reset retained state from an older recording");
    input.proof = sunshine_scene_depth::state_proof::declared;
    transition(gpu.list.Get(), image.source.Get(), rt, D3D12_RESOURCE_STATE_COMMON);
    reject_state(capture::status::missing_state, capture::record_stage::missing_state);
    require(diagnostic.observed && !diagnostic.blocked && diagnostic.observed_state == 0,
      "observed COMMON rejection was mistaken for absent evidence");
    // RESOLVE_DEST is a write state the copy leaves and restores (D2).
    transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    auto resolved = auxiliary_snapshot(gpu, shared, input, &diagnostic, policy);
    require(bool(resolved) && diagnostic.copy_state_known && diagnostic.copy_state == D3D12_RESOURCE_STATE_RESOLVE_DEST &&
      diagnostic.used_observed_state && diagnostic.observed_state == D3D12_RESOURCE_STATE_RESOLVE_DEST,
      "an observed RESOLVE_DEST did not define the copied state");
    capture::finish_diagnostic_texture(resolved, true);
    transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_RESOLVE_DEST, rt);
    D3D12_RESOURCE_BARRIER split{}; split.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    split.Flags = D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
    split.Transition = {image.source.Get(), 0, rt, D3D12_RESOURCE_STATE_COPY_SOURCE};
    gpu.list->ResourceBarrier(1, &split);
    reject_state(capture::status::incomplete_state, capture::record_stage::incomplete_state);
    require(diagnostic.pending_split && !diagnostic.blocked, "a split in transition was not refused as pending");
    split.Flags = D3D12_RESOURCE_BARRIER_FLAG_END_ONLY; gpu.list->ResourceBarrier(1, &split);
    // Its END_ONLY completes the state: the copy leaves and restores COPY_SOURCE.
    auto ended = auxiliary_snapshot(gpu, shared, input, &diagnostic, policy);
    require(bool(ended) && diagnostic.copy_state_known && diagnostic.copy_state == D3D12_RESOURCE_STATE_COPY_SOURCE &&
      diagnostic.used_observed_state && !diagnostic.pending_split && !diagnostic.blocked,
      "an ended split barrier did not define the copied state");
    capture::finish_diagnostic_texture(ended, true);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::release_diagnostic_texture(ended); ended = {};
    capture::release_diagnostic_texture(resolved); resolved = {}; capture::poll();
    transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, rt);
    D3D12_RESOURCE_BARRIER alias{}; alias.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    gpu.list->ResourceBarrier(1, &alias); // Legal wildcard alias: it changes no resource state.
    // Capture copies where the SDK consumes its source, which the game keeps
    // active there, so an earlier alias leaves the observed state admissible.
    auto aliased = record();
    require(!diagnostic.recording_invalid, "a wildcard alias invalidated the recording");
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::release_diagnostic_texture(aliased); aliased = {}; capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS %s observed-state policy format %u->%u flags=%u FG=%u: declared%u/observed%u exact bytes and restoration; strict depth/default, role, missing/COMMON, split and loss guards%s\n",
      shared ? "shared" : "local", unsigned(format), unsigned(snapshot_format), unsigned(flags), unsigned(frame_generation),
      unsigned(declared_state), unsigned(observed_state), gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  void declared_recording_color_capture(fixture &gpu, DXGI_FORMAT format, bool shared,
      DXGI_FORMAT snapshot_format = DXGI_FORMAT_UNKNOWN,
      D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
      bool frame_generation = true) {
    if (snapshot_format == DXGI_FORMAT_UNKNOWN) snapshot_format = format;
    consumer_fixture consumer(gpu);
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    constexpr auto policy = capture::texture_state_policy::prefer_observed_recording;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    texture_case image(gpu, format, 4, flags);
    texture_case ordinary(gpu, format, 4); // Deliberately lacks RT/UAV/depth capabilities.
    auto input = image.input; input.frame_generation_input = frame_generation; input.native_state = uav;
    // A UAV write state does not decay when the original recording is submitted.
    // Capture will run on a fresh recording without any source-state observation.
    transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, uav);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::record_diagnostic diagnostic;
    const auto reject = [&](const capture::input &candidate, capture::status result, capture::record_stage stage) {
      require(!auxiliary_snapshot(gpu, shared, candidate, &diagnostic, policy) &&
        diagnostic.result == result && diagnostic.stage == stage && !diagnostic.observed &&
        !diagnostic.copy_state_known && !diagnostic.used_observed_state,
        "absent-observation fallback accepted an absent, malformed or incompatible declaration");
    };
    for (const auto hint : {0u, UINT32_MAX}) {
      auto wrong = input; wrong.native_state = hint;
      reject(wrong, capture::status::missing_state, capture::record_stage::missing_state);
    }
    auto wrong = input; wrong.proof = sunshine_scene_depth::state_proof::observed_nonzero;
    reject(wrong, capture::status::missing_state, capture::record_stage::missing_state);
    // An undeclared state needs this recording's observation, which is absent.
    wrong = input; wrong.proof = sunshine_scene_depth::state_proof::unavailable;
    reject(wrong, capture::status::missing_state, capture::record_stage::missing_state);
    wrong = input; wrong.proof = static_cast<sunshine_scene_depth::state_proof>(99);
    reject(wrong, capture::status::unsupported_state, capture::record_stage::unsupported_proof);
    for (const auto hint : {std::uint32_t(D3D12_RESOURCE_STATE_VIDEO_DECODE_READ),
        std::uint32_t(D3D12_RESOURCE_STATE_RENDER_TARGET | uav)}) {
      wrong = input; wrong.native_state = hint;
      reject(wrong, capture::status::unsupported_state, capture::record_stage::unsupported_state);
    }
    for (const auto hint : {D3D12_RESOURCE_STATE_RENDER_TARGET, uav,
        D3D12_RESOURCE_STATE_DEPTH_READ, D3D12_RESOURCE_STATE_DEPTH_WRITE}) {
      wrong = ordinary.input; wrong.frame_generation_input = frame_generation; wrong.native_state = hint;
      reject(wrong, capture::status::unsupported_state, capture::record_stage::unsupported_state);
    }
    const auto record = [&] {
      auto ticket = auxiliary_snapshot(gpu, shared, input, &diagnostic, policy);
      require(bool(ticket) && diagnostic.result == capture::status::recorded && !diagnostic.observed &&
        diagnostic.copy_state_known && diagnostic.copy_state == uav && diagnostic.native_state == uav &&
        !diagnostic.used_observed_state && diagnostic.recording_cookie &&
        diagnostic.format == unsigned(format) && diagnostic.flags == unsigned(flags),
        "absent recording evidence did not preserve explicit UAV declaration provenance");
      capture::finish_diagnostic_texture(ticket, true); return ticket;
    };
    auto original = record();
    // The copy must restore UAV for this real subsequent write to be legal.
    transition(gpu.list.Get(), image.source.Get(), uav, D3D12_RESOURCE_STATE_COPY_DEST);
    image.copy(gpu, 1);
    transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, uav);
    gpu.submit(); gpu.wait(); gpu.reset();
    auto changed = record(); // Same declaration on another fresh, unobserved recording.
    gpu.submit(); gpu.wait(); gpu.reset();

    auto first_target = destination(gpu.device.Get(), snapshot_format);
    auto next_target = destination(gpu.device.Get(), snapshot_format);
    readback first_bytes(gpu, first_target.Get()), next_bytes(gpu, next_target.Get());
    ComPtr<ID3D11Texture2D> host_lease;
    capture::diagnostic_texture host_snapshot;
    std::weak_ptr<const capture::texture_reference> host_storage;
    const auto read = [&](const capture::diagnostic_ticket &ticket, ID3D12Resource *target, readback &bytes, unsigned version) {
      capture::diagnostic_texture pixels;
      require(capture::acquire_diagnostic_texture(ticket, pixels) == capture::status::ready && bool(pixels.shared_handle) == shared &&
          pixels.format == unsigned(snapshot_format),
        "declared-state auxiliary copy lost its typed storage or sharing policy");
      if (shared) {
        image.verify_host(gpu, pixels, version, nullptr, snapshot_format);
        if (!version) {
          host_snapshot = pixels;
          host_storage = pixels.ownership;
          check(gpu.host1->OpenSharedResource1(reinterpret_cast<HANDLE>(pixels.shared_handle), IID_PPV_ARGS(&host_lease)),
            "retain declared-state shared host snapshot");
        }
      }
      require(capture::copy_diagnostic_texture(native(consumer.list.Get()), native(gpu.foreign_queue.Get()),
        ticket, native(target), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "declared-state auxiliary readback copy failed");
      bytes.record(consumer.list.Get(), target);
    };
    read(original, first_target.Get(), first_bytes, 0); read(changed, next_target.Get(), next_bytes, 1);
    consumer.submit(); consumer.wait(); consumer.reset();
    first_bytes.verify(image.width, image.height, image.bpp, 0);
    next_bytes.verify(image.width, image.height, image.bpp, 1);
    capture::release_diagnostic_texture(original); capture::release_diagnostic_texture(changed);
    original = {}; changed = {}; capture::poll();
    host_snapshot.ownership = {};
    capture::poll(); capture::testing::settle_storage_releases(); // Released on a pool thread.
    if (shared) {
      require(host_storage.expired(), "shared declared-state storage retained an add-on lease after host acknowledgement");
      image.verify_host(gpu, host_snapshot, 0, host_lease.Get(), snapshot_format);
    }
    gpu.check_debug_errors();
    std::printf("PASS %s declared-state compatibility format %u->%u flags=%u FG=%u: prior-recording UAV, exact bytes/restoration, absent/malformed/flag guards%s\n",
      shared ? "shared" : "local", unsigned(format), unsigned(snapshot_format), unsigned(flags), unsigned(frame_generation),
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  void live_auxiliary_copy(fixture &gpu, DXGI_FORMAT format, unsigned bpp,
      DXGI_FORMAT target_format = DXGI_FORMAT_UNKNOWN, bool local = false,
      sunshine_scene_depth::lifetime lifetime = sunshine_scene_depth::lifetime::at_call) {
    if (target_format == DXGI_FORMAT_UNKNOWN) target_format = format;
    const bool typeless = format == DXGI_FORMAT_R8G8B8A8_TYPELESS || format == DXGI_FORMAT_B8G8R8A8_TYPELESS;
    if (typeless && gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    consumer_fixture consumer(gpu);
    texture_case image(gpu, format, bpp);
    image.input.valid_until = lifetime;
    image.input.source_present_generation = capture::source_present_generation(image.input.source);
    auto target = destination(gpu.device.Get(), target_format);
    capture::consumer_diagnostic diagnostic;
    capture::record_diagnostic producer_diagnostic;
    const auto record = [&](const capture::input &input) {
      return local ? capture::record_local_texture(native(gpu.list.Get()), input, &producer_diagnostic) :
        capture::record_diagnostic_texture(native(gpu.list.Get()), input, &producer_diagnostic);
    };
    if (lifetime != sunshine_scene_depth::lifetime::at_call) {
      auto expired = image.input;
      expired.source_present_generation = 0;
      require(!record(expired) && producer_diagnostic.result == capture::status::unsupported_lifetime,
        "long-lived auxiliary source bypassed its presentation generation");
    }
    auto wrong_state = image.input;
    wrong_state.native_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    require(!record(wrong_state) && producer_diagnostic.result == capture::status::conflicting_state &&
        producer_diagnostic.observed_state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE &&
        !producer_diagnostic.copy_state_known,
      "typed auxiliary normalization weakened the source-state guard");
    auto ticket = record(image.input);
    require(bool(ticket), "live auxiliary producer capture");
    require(producer_diagnostic.format == unsigned(format), "producer diagnostic lost original source format");
    const auto copy = [&](std::uint64_t output, std::uint64_t queue = 0) {
      return capture::copy_diagnostic_texture(native(consumer.list.Get()), queue ? queue : native(gpu.foreign_queue.Get()),
        ticket, output, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &diagnostic);
    };
    require(!copy(native(target.Get())) && diagnostic.result == capture::consumer_status::capture_not_ready,
      "unsubmitted auxiliary copy accepted");
    capture::finish_diagnostic_texture(ticket, true);
    {
      gate delayed(gpu.device.Get(), gpu.queue.Get()); delayed.arm(); gpu.submit(); gpu.reset();
      const auto before = sunshine_game3d_fixture::game_clock::wall_now();
      require(!copy(native(target.Get())) && diagnostic.result == capture::consumer_status::capture_not_ready,
        "pending producer was consumed after Reset but before completion");
      returned_while_gated(delayed, before, "auxiliary copy", "auxiliary copy waited for producer GPU");
      delayed.open(); gpu.wait();
    }
    capture::diagnostic_texture snapshot;
    const auto snapshot_format = typeless ? target_format : format;
    require(capture::acquire_diagnostic_texture(ticket, snapshot) == capture::status::ready &&
        snapshot.format == unsigned(snapshot_format) &&
        bool(snapshot.shared_handle) != local,
      "completed auxiliary snapshot lost its typed format or sharing policy");
    snapshot = {};
    if (typeless) {
      auto typeless_target = destination(gpu.device.Get(), format);
      require(!copy(native(typeless_target.Get())) && diagnostic.result == capture::consumer_status::invalid_destination,
        "normalized source allowed a typeless consumer destination");
    }
    auto wrong_format = destination(gpu.device.Get(), target_format == DXGI_FORMAT_R8G8B8A8_UNORM ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM);
    require(!copy(native(wrong_format.Get())) && diagnostic.result == capture::consumer_status::invalid_destination,
      "different typed color formats were considered copy compatible");
    auto wrong_size = destination(gpu.device.Get(), target_format, 65);
    require(!copy(native(wrong_size.Get())) && diagnostic.result == capture::consumer_status::invalid_destination,
      "different destination extent was accepted");
    ComPtr<IDXGIAdapter> warp; ComPtr<ID3D12Device> other_device;
    check(gpu.factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "WARP identity test adapter");
    check(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&other_device)), "WARP identity test device");
    auto wrong_device = destination(other_device.Get(), target_format);
    require(!copy(native(wrong_device.Get())) && diagnostic.result == capture::consumer_status::device_mismatch,
      "foreign-device destination accepted");
    require(copy(native(target.Get())), "completed auxiliary copy was not accepted on independent consumer queue");
    auto rebound = destination(gpu.device.Get(), target_format);
    require(!copy(native(rebound.Get())) && diagnostic.result == capture::consumer_status::invalid_destination,
      "one auxiliary ticket rebound to a second destination");
    require(!copy(native(target.Get()), native(gpu.queue.Get())) && diagnostic.result == capture::consumer_status::ownership_mismatch,
      "one auxiliary ticket rebound to a second consumer queue");
    require(copy(native(target.Get())), "same auxiliary ticket could not be reused in the same recording");
    readback actual(gpu, target.Get()); actual.record(consumer.list.Get(), target.Get());
    std::weak_ptr<const capture::texture_reference> source_lifetime = ticket.ownership;
    auto retained_destination = capture::retain_source(native(target.Get()));
    std::weak_ptr<const capture::source_reference> target_lifetime = retained_destination;
    retained_destination = {}; target.Reset();
    capture::release_diagnostic_texture(ticket); ticket = {};
    {
      gate delayed(gpu.device.Get(), gpu.foreign_queue.Get()); consumer.submit(); consumer.reset();
      // Dump copies never evict idle live caches: age out those of earlier cases.
      capture::testing::age_idle_storage(2000); capture::poll();
      require(!source_lifetime.expired() && !target_lifetime.expired(),
        "consumer Reset released source or destination before GPU completion");
      // The pending consumer must occupy one of the existing 32 auxiliary slots.
      std::vector<capture::diagnostic_ticket> other;
      for (unsigned i = 0; i != 31; ++i) {
        auto next = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input);
        require(bool(next), "pending consumer consumed more than one bounded auxiliary slot"); other.push_back(std::move(next));
      }
      capture::record_diagnostic exhausted;
      require(!capture::record_diagnostic_texture(native(gpu.list.Get()), image.input, &exhausted) && exhausted.result == capture::status::exhausted,
        "pending auxiliary consumer was reclaimed before its queue fence");
      for (auto &next : other) capture::release_diagnostic_texture(next);
      check(close_list(gpu.list.Get()), "cancel auxiliary pool recording"); gpu.reset(); other.clear(); capture::poll();
      delayed.open(); consumer.wait(); actual.verify(image.width, image.height, bpp); capture::poll();
      capture::testing::settle_storage_releases(); // Released on a pool thread.
      require((local ? source_lifetime.use_count() == 1 : source_lifetime.expired()) && target_lifetime.expired(),
        "completed auxiliary consumer retained a lease beyond the optional local storage cache");
    }
    if (typeless) gpu.check_debug_errors();
    std::printf("PASS %s auxiliary format %u->%u: exact cross-queue RGB/alpha, delayed producer/consumer, destination/state guards, bounded reuse\n",
      local ? "local" : "shared", unsigned(format), unsigned(target_format));
  }

  // An A8_UNORM UIAlpha is copied for the live renderer only (local
  // storage), byte for byte; a shared copy is refused, as the D3D11 host
  // cannot open a shared A8_UNORM texture.
  void local_a8_snapshot(fixture &gpu) {
    consumer_fixture consumer(gpu);
    texture_case image(gpu, DXGI_FORMAT_A8_UNORM, 1);
    capture::record_diagnostic diagnostic;
    require(!capture::record_diagnostic_texture(native(gpu.list.Get()), image.input, &diagnostic) &&
        diagnostic.result == capture::status::unsupported_resource, "a shared A8_UNORM snapshot was recorded");
    auto ticket = capture::record_local_texture(native(gpu.list.Get()), image.input, &diagnostic);
    require(bool(ticket), "a live A8_UNORM UIAlpha snapshot was not recorded");
    capture::finish_diagnostic_texture(ticket, true);
    gpu.submit(); gpu.wait(); gpu.reset();
    const auto queue = native(gpu.foreign_queue.Get());
    capture::diagnostic_texture snapshot;
    require(capture::acquire_local_texture(ticket, queue, snapshot) == capture::status::ready &&
        snapshot.format == unsigned(DXGI_FORMAT_A8_UNORM), "a live A8_UNORM snapshot was not ready as A8_UNORM");
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_A8_UNORM);
    require(capture::copy_local_texture(native(consumer.list.Get()), queue, ticket, native(target.Get()),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "a live A8_UNORM snapshot was not copied");
    readback actual(gpu, target.Get()); actual.record(consumer.list.Get(), target.Get());
    consumer.submit(); consumer.wait(); consumer.reset();
    actual.verify(image.width, image.height, 1);
    capture::release_diagnostic_texture(ticket); capture::poll();
    std::puts("PASS live A8_UNORM UIAlpha snapshot: exact bytes on a consumer queue; a shared copy refused");
  }

  void local_same_queue_ordered_capture(fixture &gpu) {
    consumer_fixture consumer(gpu);
    texture_case image(gpu, DXGI_FORMAT_R10G10B10A2_UNORM, 4);
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R10G10B10A2_UNORM);
    auto other_target = destination(gpu.device.Get(), DXGI_FORMAT_R10G10B10A2_UNORM);
    auto local = capture::record_local_texture(native(gpu.list.Get()), image.input);
    auto shared = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input);
    auto failed = capture::record_local_texture(native(gpu.list.Get()), image.input);
    require(local && shared && failed, "same-queue ordered auxiliary capture setup failed");
    capture::finish_diagnostic_texture(shared, true);
    capture::finish_diagnostic_texture(failed, false);
    capture::diagnostic_texture pixels;
    capture::consumer_diagnostic diagnostic;
    const auto copy = [&](const capture::diagnostic_ticket &ticket, std::uint64_t queue, ID3D12Resource *output) {
      return capture::copy_local_texture(native(consumer.list.Get()), queue, ticket,
        native(output), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &diagnostic);
    };
    require(capture::acquire_local_texture(local, native(gpu.queue.Get()), pixels) == capture::status::recorded &&
        !copy(local, native(gpu.queue.Get()), target.Get()), "unsubmitted local snapshot became GPU-readable");
    readback actual(gpu, target.Get());
    std::weak_ptr<const capture::texture_reference> source_lifetime = local.ownership;
    std::weak_ptr<const capture::source_reference> target_lifetime;
    {
      gate delayed(gpu.device.Get(), gpu.queue.Get()); delayed.arm();
      gpu.submit(); // Keep the producer closed and its GPU submission blocked.
      const auto before = sunshine_game3d_fixture::game_clock::wall_now();
      require(capture::acquire_local_texture(local, native(gpu.queue.Get()), pixels) == capture::status::recorded &&
          !copy(local, native(gpu.queue.Get()), target.Get()), "unfinished SDK call admitted local pixels");
      capture::finish_diagnostic_texture(local, true);
      require(capture::acquire_diagnostic_texture(local, pixels) == capture::status::submitted &&
          capture::acquire_local_texture(local, native(gpu.foreign_queue.Get()), pixels) == capture::status::submitted &&
          !copy(local, native(gpu.foreign_queue.Get()), target.Get()),
        "shared/foreign acquisition bypassed in-flight producer completion or recording retirement");
      require(capture::acquire_local_texture(shared, native(gpu.queue.Get()), pixels) == capture::status::unsupported_resource &&
          !copy(shared, native(gpu.queue.Get()), target.Get()), "shared dump ticket opted into local-only ordered reads");
      require(capture::acquire_local_texture(failed, native(gpu.queue.Get()), pixels) == capture::status::failed &&
          !copy(failed, native(gpu.queue.Get()), target.Get()), "failed SDK capture became readable through local ordering");
      require(capture::acquire_local_texture(local, native(gpu.queue.Get()), pixels) == capture::status::ready &&
          !pixels.producer_recording_retired && pixels.producer_fence && !pixels.shared_handle &&
          pixels.producer_queue == native(gpu.queue.Get()) && pixels.format == DXGI_FORMAT_R10G10B10A2_UNORM,
        "submitted local same-queue snapshot still required CPU completion or producer Reset");
      require(!capture::copy_diagnostic_texture(native(consumer.list.Get()), native(gpu.queue.Get()), local,
          native(target.Get()), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &diagnostic),
        "strict diagnostic copy was weakened by local snapshot support");
      require(copy(local, native(gpu.queue.Get()), target.Get()), "same-queue GPU-ordered local copy was rejected");
      // Observe the wrapper retained by the successful copy. The source
      // registry itself is weak; an earlier temporary wrapper is a different
      // lifetime and can expire before this destination lease is established.
      auto target_reference = capture::retain_source(native(target.Get()));
      target_lifetime = target_reference;
      target_reference = {};
      require(!copy(local, native(gpu.queue.Get()), other_target.Get()) &&
          !copy(local, native(gpu.foreign_queue.Get()), target.Get()),
        "ordered local copy rebound its destination or consuming queue");
      returned_while_gated(delayed, before, "local auxiliary admission and copy",
        "local auxiliary admission/copy waited for GPU completion");
      actual.record(consumer.list.Get(), target.Get());
      check(close_list(consumer.list.Get()), "ordered consumer close");
      execute(gpu.queue.Get(), consumer.list.Get());
      pixels = {};
      capture::release_diagnostic_texture(local); local = {};
      capture::release_diagnostic_texture(shared); shared = {};
      capture::release_diagnostic_texture(failed); failed = {};
      target.Reset(); gpu.reset(); consumer.reset(); capture::poll();
      require(!source_lifetime.expired() && !target_lifetime.expired(),
        "ordered consumer Reset released source/destination before queued GPU work completed");
      delayed.open(); gpu.wait(); actual.verify(image.width, image.height, 4); capture::poll();
      require(target_lifetime.expired(), "ordered local consumer retained destination after GPU retirement");
    }
    gpu.check_debug_errors();
    std::puts("PASS local same-queue pending GPU copy: strict shared/foreign rejection, exact R10 bytes, no wait, fixed consumer/destination and fence retirement");
  }

  // The Witcher 3 layout (D3D12Core 1.619, FG off): the runtime moves each
  // list to a method table inside the object at its first Reset, holding its
  // own functions and none of the observer's module-table hooks. The UI
  // layer asks the capture owner at the clear of a simultaneous-access target
  // (render_target_clear_copy): until 11-03 every such recording was
  // unobserved, so the layer was never copied, and each execution unproved
  // every state (uncovered). The execution hook now writes the observer's
  // hooks into that table and stamps the list: the recording that straddled
  // the move stays unobserved, every later one is observed (copied with
  // legacy barriers where the clearing list transitioned the target to
  // RENDER_TARGET, and from RENDER_TARGET where it named nothing and the
  // barrier-free clear promotes it: option 2, The Witcher 3's FG-off
  // layer, once one whole observed recording of such a clear closed without
  // an enhanced barrier on it), and one during which a third party put the
  // runtime's function back is unobserved again until the next execution
  // writes the hook again; so is one that began in a table no hook covers
  // and dispatches through the hooked table again before its execution (a
  // dispatch gap). The runtime's object cannot hold a table of the test's,
  // so the copied table is registered as the list's own (the observer takes
  // only a table inside the list object as one).
  void moved_table_clear_boundary(fixture &gpu) {
    if (!gpu.pristine_list[80]) {
      std::puts("SKIP moved-table clear boundary: the list's own object has no CommandList7 table to copy");
      return;
    }
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    ComPtr<ID3D12CommandAllocator> allocator, spare;
    ComPtr<ID3D12GraphicsCommandList> list;
    check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "moved-table allocator");
    check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&spare)), "moved-table spare allocator");
    check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
      "moved-table list");
    created(list.Get());
    capture::observe_command(native(list.Get())); capture::poll();
    check(close_list(list.Get()), "moved-table initial close");
    const auto restart = [&] {
      check(spare->Reset(), "moved-table allocator reset");
      check(reset_list(list.Get(), spare.Get()), "moved-table list reset");
      std::swap(allocator, spare);
    };
    // The first Reset moves the list to its own table.
    restart();
    auto **object = reinterpret_cast<void ***>(list.Get());
    void **const module_table = *object;
    std::vector<void *> own(gpu.pristine_list.begin(), gpu.pristine_list.end());
    *object = own.data();
    observer::own_table_for_testing(native(list.Get()), own.data());
    struct restore_vtable {
      void ***object; void **table;
      ~restore_vtable() { *object = table; observer::own_table_for_testing(0, nullptr); }
    } restore{object, module_table};
    // A depth texture the executed-list proof holds (its DEPTH_WRITE stays
    // proven only while every list executed on the queue is observed), and
    // the UI layer's target: simultaneous access, in COMMON.
    D3D12_RESOURCE_DESC desc{}; desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 64; desc.Height = 48; desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R32_TYPELESS; desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    const auto properties = heap(D3D12_HEAP_TYPE_DEFAULT);
    ComPtr<ID3D12Resource> depth, target, copy;
    check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
      nullptr, IID_PPV_ARGS(&depth)), "moved-table depth");
    capture::resource_created(native(depth.Get()), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    D3D12_CLEAR_VALUE transparent{}; transparent.Format = desc.Format;
    check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
      &transparent, IID_PPV_ARGS(&target)), "moved-table UI target");
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
      nullptr, IID_PPV_ARGS(&copy)), "moved-table UI copy");
    ComPtr<ID3D12DescriptorHeap> views;
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{}; heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; heap_desc.NumDescriptors = 1;
    check(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views)), "moved-table RTV heap");
    gpu.device->CreateRenderTargetView(target.Get(), nullptr, views->GetCPUDescriptorHandleForHeapStart());
    const auto queue = native(gpu.queue.Get());
    const auto decide = [&] { return capture::render_target_clear_copy(native(list.Get()), native(target.Get())); };
    const auto clear = [&] {
      const float zero[4]{};
      list->ClearRenderTargetView(views->GetCPUDescriptorHandleForHeapStart(), zero, 0, nullptr);
    };
    // The UI layer's legacy copy at the clear (game3d_ui_layer.cpp
    // record_into), then the game's clear.
    const auto copied = [&] {
      transition(list.Get(), copy.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
      transition(list.Get(), target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
      list->CopyResource(copy.Get(), target.Get());
      transition(list.Get(), target.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
      transition(list.Get(), copy.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    };
    const auto run = [&] { check(close_list(list.Get()), "moved-table close"); execute(gpu.queue.Get(), list.Get()); gpu.wait(); };
    const auto uncovered = [] { return capture::proven_counts().uncovered; };
    capture::proven_state proven;
    // The recording that straddled the move: unobserved; its execution
    // counts as uncovered and unproves the depth.
    const auto first_uncovered = uncovered();
    transition(list.Get(), target.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto basis = decide();
    require(!basis.admitted() && basis.refused == capture::clear_copy_refusal::unobserved,
      "a clearing list that moved to its own table before any hook reached it was not refused as unobserved");
    clear();
    run();
    require(uncovered() == first_uncovered + 1 && !capture::last_proven_state(native(depth.Get()), queue, proven),
      "the execution of a list no hook covered was not counted uncovered");
    capture::resource_created(native(depth.Get()), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    // Every later recording is observed: the transitioned target is copied
    // with legacy barriers (option 1c), the depth stays proven.
    restart();
    transition(list.Get(), target.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    basis = decide();
    require(basis.admitted() && !basis.enhanced && basis.refused == capture::clear_copy_refusal::none,
      "a clearing list in its own table, observed since its first execution, did not admit the legacy copy");
    copied();
    clear();
    run();
    require(uncovered() == first_uncovered + 1 && capture::last_proven_state(native(depth.Get()), queue, proven) &&
        proven.value == D3D12_RESOURCE_STATE_DEPTH_WRITE,
      "the execution of a list observed through its own table unproved the depth or counted as uncovered");
    // A clearing list that names nothing of the target, whose barrier-free
    // clear promotes it from COMMON: its first such clear is deferred until
    // its recording closes without an enhanced barrier naming the target
    // (unproven), then copied from RENDER_TARGET with legacy barriers (option
    // 2, owner ruling 11-03), legal under the debug layer.
    restart();
    basis = decide();
    require(!basis.admitted() && basis.refused == capture::clear_copy_refusal::unproven,
      "the first barrier-free clear of the simultaneous target was not deferred as unproven");
    clear();
    run();
    restart();
    basis = decide();
    require(basis.admitted() && !basis.enhanced && basis.promoted,
      "an observed clearing list that names nothing of the simultaneous target did not admit the copy from its promotion");
    copied();
    clear();
    run();
    // A third party puts the runtime's function back during a recording:
    // unobserved (its earlier barriers no longer prove anything), counted
    // uncovered at its execution, which writes the hook again.
    restart();
    own[26] = gpu.pristine_list[26];
    transition(list.Get(), target.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    basis = decide();
    require(!basis.admitted() && basis.refused == capture::clear_copy_refusal::unobserved,
      "a clearing list whose own table lost the hook was not refused as unobserved");
    clear();
    run();
    require(uncovered() == first_uncovered + 2 && own[26] != gpu.pristine_list[26],
      "a list whose own table lost the hook was not counted uncovered, or its execution did not write the hook again");
    capture::resource_created(native(depth.Get()), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    restart();
    transition(list.Get(), target.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    basis = decide();
    require(basis.admitted() && !basis.enhanced, "the recording after the hook was written again was not observed");
    copied();
    clear();
    run();
    require(uncovered() == first_uncovered + 2, "the recording after the hook was written again counted as uncovered");
    // A recording that begins in a table no hook covers (the runtime's
    // functions at its Reset, as a runtime that rebuilt the table there would
    // leave them) and dispatches through the hooked table again before its
    // clear and its execution: the hooks may have missed what it recorded
    // meanwhile, so it is unobserved and its execution counts as uncovered,
    // though the table it executes from holds the hooks and an older stamp.
    std::vector<void *> unhooked(gpu.pristine_list.begin(), gpu.pristine_list.end());
    *object = unhooked.data();
    restart();
    *object = own.data();
    transition(list.Get(), target.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    basis = decide();
    require(!basis.admitted() && basis.refused == capture::clear_copy_refusal::unobserved,
      "a recording that began in a table no hook covered was observed once it dispatched through the hooked table again");
    clear();
    run();
    require(uncovered() == first_uncovered + 3,
      "the execution of a recording that began in a table no hook covered was not counted uncovered");
    gpu.check_debug_errors();
    restart();
    check(close_list(list.Get()), "moved-table final close");
    capture::resource_destroyed(sunshine_native_identity::resource_cookie(depth.Get()));
    destroyed(list.Get());
    capture::command_destroyed(native(list.Get()));
    std::puts("PASS moved method table (D3D12Core 1.619's per-object table): the recording that straddles the move, one whose "
      "table lost the hook and one that began in a table no hook covers are unobserved and uncovered; every recording after "
      "an execution wrote the hooks is observed: a transitioned simultaneous UI target is copied with legacy barriers, an "
      "untransitioned one from its promotion after its first clear's recording closed without an enhanced barrier on it");
  }

  void immediate_consumer_without_list_hooks(fixture &gpu) {
    // A runtime's immediate list is never reported by ReShade's lifecycle, and
    // D3D12Core 1.619 can move it to a per-object method table, which the
    // execution hook writes no hook into (it has no recording cookie). Its
    // observed submission and the queue fence retire the read, and nothing is
    // released before that GPU work.
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "immediate allocator");
    check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
      "immediate list");
    auto **object = reinterpret_cast<void ***>(list.Get());
    void **const original = *object;
    constexpr std::size_t list7_methods = 81; // ID3D12GraphicsCommandList7::Barrier is slot 80.
    std::vector<void *> swapped(original, original + list7_methods);
    *object = swapped.data();
    struct restore_vtable { void ***object; void **table; ~restore_vtable() { *object = table; } } restore{object, original};
    // Its sighting registers and refuses nothing (a per-object table is no
    // slot to share); recordings and captures persist.
    capture::observe_command(native(list.Get())); capture::poll();
    check(close_list(gpu.list.Get()), "close the recording open at its sighting"); gpu.reset();
    texture_case image(gpu, DXGI_FORMAT_R10G10B10A2_UNORM, 4);
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R10G10B10A2_UNORM);
    auto local = capture::record_local_texture(native(gpu.list.Get()), image.input);
    require(bool(local), "immediate consumer source capture");
    gpu.submit();
    capture::finish_diagnostic_texture(local, true);
    capture::diagnostic_texture pixels;
    capture::consumer_diagnostic diagnostic;
    require(capture::acquire_local_texture(local, native(gpu.queue.Get()), pixels) == capture::status::ready,
      "submitted same-queue local snapshot was not readable");
    const auto copy = [&](bool immediate) {
      return capture::copy_local_texture(native(list.Get()), native(gpu.queue.Get()), local,
        native(target.Get()), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &diagnostic, immediate);
    };
    require(!copy(false) && diagnostic.result == capture::consumer_status::observer_not_ready,
      "a list ReShade's lifecycle never reported was read as a game list");
    require(copy(true) && !diagnostic.cookie && copy(true), "immediate consumer without list hooks was rejected");
    readback actual(gpu, target.Get());
    actual.record(list.Get(), target.Get());
    auto target_reference = capture::retain_source(native(target.Get()));
    std::weak_ptr<const capture::source_reference> target_lifetime = target_reference;
    target_reference = {};
    pixels = {};
    capture::release_diagnostic_texture(local); local = {};
    target.Reset(); capture::poll();
    require(!target_lifetime.expired(), "an unsubmitted immediate read released its destination");
    check(list->Close(), "immediate close");
    ID3D12CommandList *values[]{list.Get()};
    gpu.queue->ExecuteCommandLists(1, values);
    gpu.wait(); actual.verify(image.width, image.height, 4); gpu.reset(); capture::poll();
    require(target_lifetime.expired(), "the submitted immediate read was not retired by its queue fence");
    {
      // A list open in ReShade's lifecycle keeps the recording lease, whose
      // checks also prove it open and outside a render pass: completion alone
      // does not release it before the recording's Reset.
      consumer_fixture covered(gpu);
      auto next = capture::record_local_texture(native(gpu.list.Get()), image.input);
      require(bool(next), "covered immediate source capture");
      gpu.submit();
      capture::finish_diagnostic_texture(next, true);
      auto output = destination(gpu.device.Get(), DXGI_FORMAT_R10G10B10A2_UNORM);
      require(capture::acquire_local_texture(next, native(gpu.queue.Get()), pixels) == capture::status::ready &&
          capture::copy_local_texture(native(covered.list.Get()), native(gpu.queue.Get()), next, native(output.Get()),
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &diagnostic, true) && diagnostic.cookie,
        "a covered immediate list did not keep its recording lease");
      readback copied(gpu, output.Get());
      copied.record(covered.list.Get(), output.Get());
      auto reference = capture::retain_source(native(output.Get()));
      std::weak_ptr<const capture::source_reference> output_lifetime = reference;
      reference = {}; pixels = {};
      capture::release_diagnostic_texture(next); next = {};
      output.Reset();
      check(close_list(covered.list.Get()), "covered immediate close");
      execute(gpu.queue.Get(), covered.list.Get());
      gpu.wait(); copied.verify(image.width, image.height, 4); gpu.reset(); capture::poll();
      require(!output_lifetime.expired(), "a covered immediate read was released before its recording Reset");
      covered.reset();
      require(output_lifetime.expired(), "a covered immediate read outlived its Reset and fence");
    }
    gpu.check_debug_errors();
    std::puts("PASS immediate consumer: a runtime list outside ReShade's lifecycle uses its observed submission and fence; a reported list keeps the recording lease");
  }

  void list_lifecycle_coverage(fixture &gpu) {
    // ReShade's list lifecycle is the only source of capture coverage: a list
    // is covered while it is open outside a render pass. The barrier hooks
    // supply its resource states when they see it; otherwise the declared
    // state applies.
    using event = capture::list_event;
    texture_case image(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    const auto list = native(gpu.list.Get());
    const auto record = [&](std::uint64_t command) {
      auto ticket = capture::record_local_texture(command, image.input);
      if (ticket) { capture::finish_diagnostic_texture(ticket, false); capture::release_diagnostic_texture(ticket); }
      return bool(ticket);
    };
    auto last = capture::list_coverage();
    const auto counted = [&](const char *expected, auto check) {
      const auto now = capture::list_coverage();
      require(check(last, now), expected);
      last = now;
    };
    require(record(list), "an open list rejected a capture");
    counted("an open hooked list was not counted with observed states", [](const auto &a, const auto &b) {
      return b.covered == a.covered + 1 && b.states_observed == a.states_observed + 1 && b.states_declared == a.states_declared; });
    capture::observe_list_event(list, event::pass_begin);
    require(!record(list), "a capture was admitted inside ReShade's render pass");
    counted("a lifecycle render pass was not counted", [](const auto &a, const auto &b) {
      return b.pass == a.pass + 1 && b.covered == a.covered; });
    capture::observe_list_event(list, event::pass_end);
    require(record(list), "the end of ReShade's render pass did not readmit captures");
    capture::observe_list_event(list, event::closed);
    require(!record(list), "a capture was admitted after ReShade's Close");
    counted("a lifecycle close was not counted", [](const auto &a, const auto &b) { return b.closed == a.closed + 1; });
    capture::observe_list_event(list, event::reset);
    require(record(list), "ReShade's Reset did not reopen the recording");
    // A closed list stays closed through its submission (not a lifecycle event)
    // until ReShade reports its next Reset, so a native Reset that bypassed
    // ReShade never readmits it.
    capture::observe_list_event(list, event::closed);
    require(!record(list), "a capture was admitted after the list was submitted");
    counted("a submitted list was not counted as closed", [](const auto &a, const auto &b) { return b.closed == a.closed + 1; });
    capture::observe_list_event(list, event::reset);
    require(record(list), "ReShade's Reset did not reopen a submitted list");
    capture::observe_list_event(list, event::destroyed);
    require(!record(list), "a list no longer known to ReShade admitted a capture");
    counted("a destroyed lifecycle was still tracked", [](const auto &a, const auto &b) { return b.unknown == a.unknown + 1; });
    capture::observe_list_event(list, event::created);
    require(record(list), "ReShade's created event did not cover the list");
    gpu.submit(); gpu.wait(); gpu.reset();

    // Every game list Resets, Closes and runs render passes many times per
    // frame. Only the Reset of a recording that a capture names (a copy, a
    // nomination's metadata alone, or a read) takes the capture lock.
    {
      const auto locks = [] {
        const auto values = capture::capture_lock_values();
        return values.game.locks + values.present.locks;
      };
      const auto cycle = [&](std::uint64_t command) {
        const auto before = locks();
        for (const auto value : {event::pass_begin, event::pass_end, event::closed, event::reset})
          capture::observe_list_event(command, value);
        return locks() - before;
      };
      require(!cycle(list), "a recording without a capture took the capture lock at a render pass, its Close or its Reset");
      require(record(list) && cycle(list) == 1, "the Reset of a recording with a copy did not retire it under the capture lock");
      require(!cycle(list), "a recording kept the mark of the recording before it");
      consumer_fixture reader(gpu);
      auto snapshot = capture::record_local_texture(list, image.input);
      require(bool(snapshot), "the snapshot to read was refused");
      gpu.submit();
      capture::finish_diagnostic_texture(snapshot, true);
      auto output = destination(gpu.device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
      require(capture::copy_local_texture(native(reader.list.Get()), native(gpu.queue.Get()), snapshot, native(output.Get()),
          D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, true) && cycle(native(reader.list.Get())) == 1,
        "the Reset of a recording with a read did not retire it under the capture lock");
      capture::release_diagnostic_texture(snapshot);
      gpu.wait(); gpu.reset();
      texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
      fixture_clock().hitch(sunshine_freshness::association_ms + 20);
      capture::present(native(gpu.queue.Get()), 0); // No frame wants depth any more: metadata alone.
      auto nomination = evaluation_input(depth, 92, 103);
      nomination.sequence = 1; nomination.tick = fixture_clock().now();
      nomination.source_present_generation = capture::source_present_generation(nomination.source);
      capture::record_diagnostic diagnostic;
      const auto ticket = capture::nominate_evaluation(list, nomination, UINT64_MAX, &diagnostic);
      capture::finish(ticket, true);
      require(ticket && diagnostic.result == capture::status::inactive && cycle(list) == 1,
        "the Reset of a recording with a nomination's metadata did not retire it under the capture lock");
      capture::retire_source(nomination.provider, nomination.epoch, nomination.source_id);
      gpu.submit(); gpu.wait(); gpu.reset();
    }

    // A game list ReShade never reported is not covered, hooks or not.
    last = capture::list_coverage();
    {
      ComPtr<ID3D12CommandAllocator> allocator;
      ComPtr<ID3D12GraphicsCommandList> unreported;
      check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "unreported allocator");
      check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&unreported)),
        "unreported list");
      require(!record(native(unreported.Get())), "a list unknown to ReShade's lifecycle admitted a capture");
      counted("a list unknown to ReShade was not counted", [](const auto &a, const auto &b) {
        return b.unknown == a.unknown + 1 && b.covered == a.covered; });
      check(unreported->Close(), "unreported list close");
    }

    // ReShade's own immediate list is never reported by its list events. Once
    // registered, each observed submission ends its recording and begins the
    // next, as ReShade resets it right after submitting it.
    {
      ComPtr<ID3D12CommandAllocator> allocator, spare;
      ComPtr<ID3D12GraphicsCommandList> runtime;
      check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "runtime allocator");
      check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&spare)), "runtime spare allocator");
      check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&runtime)),
        "runtime list");
      const auto list_native = native(runtime.Get());
      require(!record(list_native), "an unregistered runtime list admitted a capture");
      capture::observe_runtime_list(list_native, 0); // No observed queue.
      require(!record(list_native), "a runtime list without an observed queue was registered");
      capture::observe_runtime_list(list_native, native(gpu.queue.Get()));
      last = capture::list_coverage();
      require(record(list_native), "a registered runtime list rejected a capture");
      counted("a registered runtime list was not covered", [](const auto &a, const auto &b) {
        return b.covered == a.covered + 1; });
      const auto first = observer::get_recording_cookie(list_native);
      check(runtime->Close(), "runtime list close");
      ID3D12CommandList *values[]{runtime.Get()};
      gpu.queue->ExecuteCommandLists(1, values); gpu.wait();
      const auto next = observer::get_recording_cookie(list_native);
      require(first && next && next != first, "an observed runtime submission did not begin the next recording");
      check(runtime->Reset(spare.Get(), nullptr), "runtime list reset");
      require(record(list_native), "the next runtime recording was not admitted");
      // A ReShade event for the same object proves a game list reused it.
      capture::observe_list_event(list_native, event::created);
      const auto reported = observer::get_recording_cookie(list_native);
      check(close_list(runtime.Get()), "reused list close"); execute(gpu.queue.Get(), runtime.Get()); gpu.wait();
      require(observer::get_recording_cookie(list_native) == reported && !record(list_native),
        "a reported list kept the runtime list's submission-driven recordings");
      capture::observe_list_event(list_native, event::destroyed);
    }

    // ReShade destroys an immediate list with its queue, so a retired queue
    // frees its lists' places: a game that creates its presenting queue again
    // and again (frame generation switched on and off) keeps each new list
    // covered.
    {
      std::vector<std::pair<ComPtr<ID3D12CommandAllocator>, ComPtr<ID3D12GraphicsCommandList>>> lists; // Each at its own address.
      const auto covered = [&](ID3D12CommandQueue *queue) {
        auto &[allocator, immediate] = lists.emplace_back();
        check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "immediate allocator");
        check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&immediate)),
          "immediate list");
        capture::observe_runtime_list(native(immediate.Get()), native(queue));
        const bool recorded = record(native(immediate.Get()));
        check(immediate->Close(), "immediate list close");
        return recorded;
      };
      const auto presenting = [&] {
        D3D12_COMMAND_QUEUE_DESC desc{}; desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ComPtr<ID3D12CommandQueue> queue;
        check(gpu.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "presenting queue");
        capture::observe_queue(native(queue.Get()));
        return queue;
      };
      const auto old = presenting();
      while (lists.size() != 9 && covered(old.Get())) {}
      require(lists.size() > 1, "the table of immediate lists took no list");
      capture::retire_queue(native(old.Get()));
      const auto next = presenting();
      require(covered(next.Get()), "the immediate lists of a retired queue kept their places: a new presenting queue's list was not covered");
      capture::retire_queue(native(next.Get()));
    }

    // A list in a table of its own (as after a D3D12Core 1.619 Reset) that no
    // execution has written the hooks into (copied from the hooked table, so
    // it holds them, but unstamped) is covered by ReShade's lifecycle with its
    // declared state.
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> refused;
    check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "unhookable allocator");
    check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&refused)),
      "unhookable list");
    auto **object = reinterpret_cast<void ***>(refused.Get());
    void **const original = *object;
    constexpr std::size_t list7_methods = 81;
    std::vector<void *> swapped(original, original + list7_methods);
    *object = swapped.data();
    struct restore_vtable { void ***object; void **table; ~restore_vtable() { *object = table; } } restore{object, original};
    const auto unhookable = native(refused.Get());
    capture::observe_list_event(unhookable, event::created);
    // Its sighting registers and refuses nothing; the next recording
    // (ReShade's Reset) is admitted.
    record(unhookable);
    capture::observe_list_event(unhookable, event::reset);
    last = capture::list_coverage();
    require(!observer::states_ready(unhookable) && record(unhookable),
      "an unhookable list open in ReShade's lifecycle rejected a capture");
    counted("an unhookable list was not counted with its declared state", [](const auto &a, const auto &b) {
      return b.covered == a.covered + 1 && b.states_declared == a.states_declared + 1 && b.states_observed == a.states_observed; });
    capture::observe_list_event(unhookable, event::closed);
    require(!record(unhookable), "an unhookable list admitted a capture after ReShade's Close");
    capture::observe_list_event(unhookable, event::destroyed);
    require(!record(unhookable), "an unhookable list unknown to ReShade admitted a capture");
    check(refused->Close(), "unhookable list close");
    check(close_list(gpu.list.Get()), "close the recording open at its sighting"); gpu.reset();
    gpu.check_debug_errors();
    std::puts("PASS list lifecycle coverage: ReShade's created/Reset/Close/submit/render pass decide admission, unreported lists are rejected, a registered runtime list follows its submissions, an unhookable list uses its declared state");
  }

  void enhanced_barrier_capture(fixture &gpu) {
    // A game texture in an enhanced (CommandList7) layout: the capture leaves
    // and restores its exact layout and access with enhanced barriers (the
    // D3D12 contract forbids a legacy barrier on it), copies exact pixels,
    // and the game's next Barrier from that layout stays valid, so its later
    // write never reaches the snapshot.
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
    ComPtr<ID3D12GraphicsCommandList7> list7;
    if (FAILED(gpu.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options, sizeof(options))) ||
        !options.EnhancedBarriersSupported || FAILED(gpu.list.As(&list7))) {
      std::puts("SKIP enhanced barrier capture: no enhanced barriers on this device or runtime");
      return;
    }
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    capture::observe_command(native(gpu.list.Get())); capture::poll();
    const auto barrier = [&](ID3D12Resource *resource, D3D12_BARRIER_SYNC sync_before, D3D12_BARRIER_ACCESS access_before,
        D3D12_BARRIER_LAYOUT before, D3D12_BARRIER_SYNC sync_after, D3D12_BARRIER_ACCESS access_after, D3D12_BARRIER_LAYOUT after) {
      D3D12_TEXTURE_BARRIER value{};
      value.SyncBefore = sync_before; value.SyncAfter = sync_after;
      value.AccessBefore = access_before; value.AccessAfter = access_after;
      value.LayoutBefore = before; value.LayoutAfter = after;
      value.pResource = resource;
      value.Subresources.IndexOrFirstMipLevel = UINT32_MAX;
      D3D12_BARRIER_GROUP group{};
      group.Type = D3D12_BARRIER_TYPE_TEXTURE; group.NumBarriers = 1; group.pTextureBarriers = &value;
      list7->Barrier(1, &group);
    };
    for (const auto layout : {D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ,
        D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_COMMON}) {
      const bool direct = layout >= D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON;
      texture_case image(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 4); // Left in NON_PIXEL_SHADER_RESOURCE by a legacy barrier.
      // The contract: a legacy state returns to COMMON before an enhanced
      // barrier, which then begins from the COMMON layout with ACCESS_COMMON
      // after that access on the same list (SyncBefore NONE would deny it).
      transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
      barrier(image.source.Get(), D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_LAYOUT_COMMON,
        D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_ACCESS_SHADER_RESOURCE, layout);
      auto input = image.input; input.proof = sunshine_scene_depth::state_proof::observed_nonzero; input.native_state = 0;
      capture::record_diagnostic diagnostic;
      auto ticket = capture::record_local_texture(native(gpu.list.Get()), input, &diagnostic);
      require(bool(ticket) && diagnostic.observed && !diagnostic.blocked && diagnostic.observed_enhanced &&
          diagnostic.observed_layout == std::uint32_t(layout) && diagnostic.observed_access == D3D12_BARRIER_ACCESS_SHADER_RESOURCE &&
          diagnostic.enhanced_copy && diagnostic.copy_state_known && diagnostic.used_observed_state,
        "an enhanced layout was not copied with its exact layout and access");
      // The game continues from its own layout: a write after the capture.
      barrier(image.source.Get(), D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_ACCESS_SHADER_RESOURCE, layout,
        D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST,
        direct ? D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST : D3D12_BARRIER_LAYOUT_COPY_DEST);
      image.copy(gpu, 1);
      capture::finish_diagnostic_texture(ticket, true);
      gpu.submit(); gpu.wait();
      capture::diagnostic_texture pixels;
      require(capture::acquire_local_texture(ticket, native(gpu.queue.Get()), pixels) == capture::status::ready,
        "the enhanced-barrier capture was not readable");
      {
        consumer_fixture consumer(gpu);
        auto output = destination(gpu.device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
        capture::consumer_diagnostic copied_diagnostic;
        require(capture::copy_local_texture(native(consumer.list.Get()), native(gpu.queue.Get()), ticket, native(output.Get()),
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &copied_diagnostic, true), "enhanced-barrier capture copy failed");
        readback copied(gpu, output.Get());
        copied.record(consumer.list.Get(), output.Get());
        pixels = {};
        check(close_list(consumer.list.Get()), "enhanced consumer close");
        execute(gpu.queue.Get(), consumer.list.Get());
        gpu.wait(); copied.verify(image.width, image.height, 4, 0);
        capture::release_diagnostic_texture(ticket); ticket = {};
        consumer.reset();
      }
      gpu.reset(); capture::poll();
      gpu.check_debug_errors();
      std::printf("PASS enhanced barrier layout %u: exact layout/access restored around the copy, exact pixels before the game's next write%s\n",
        unsigned(layout), gpu.debug_messages ? "; D3D12 validation clean" : "");
    }
  }

  // The enhanced-layout latch (the contract matrix's D6 and N8) on real
  // lists: an executed list's enhanced barrier latches a depth-stencil texture
  // tracked from its creation and a colour source watched from its retention.
  // A later copy whose recording names nothing then takes no legacy barrier
  // from its claim: a claim is copied with enhanced barriers from whichever
  // layout that list proved where the claim names that layout (D6-relax), and
  // discarded at execution when the proof changed meanwhile; a claim of
  // another layout (NGX's contract and an at-call UI declaration included) is
  // refused, also where an unexecuted earlier list makes the proof stale. The
  // Generic end-of-frame copy still copies from the proven layout itself
  // (D10b).
  void enhanced_layout_latch(fixture &gpu) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
    ComPtr<ID3D12GraphicsCommandList7> probe;
    if (FAILED(gpu.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options, sizeof(options))) ||
        !options.EnhancedBarriersSupported || FAILED(gpu.list.As(&probe))) {
      std::puts("SKIP enhanced-layout latch: no enhanced barriers on this device or runtime");
      return;
    }
    probe.Reset();
    namespace generic = sunshine_api_contract::generic;
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    const auto barrier = [&](ID3D12GraphicsCommandList *list, ID3D12Resource *resource, D3D12_BARRIER_ACCESS access_before,
        D3D12_BARRIER_LAYOUT before, D3D12_BARRIER_ACCESS access_after, D3D12_BARRIER_LAYOUT after) {
      ComPtr<ID3D12GraphicsCommandList7> list7;
      check(list->QueryInterface(IID_PPV_ARGS(&list7)), "latch barrier list");
      D3D12_TEXTURE_BARRIER value{};
      value.SyncBefore = value.SyncAfter = D3D12_BARRIER_SYNC_ALL;
      value.AccessBefore = access_before; value.AccessAfter = access_after;
      value.LayoutBefore = before; value.LayoutAfter = after;
      value.pResource = resource;
      value.Subresources.IndexOrFirstMipLevel = UINT32_MAX;
      D3D12_BARRIER_GROUP group{};
      group.Type = D3D12_BARRIER_TYPE_TEXTURE; group.NumBarriers = 1; group.pTextureBarriers = &value;
      list7->Barrier(1, &group);
    };
    constexpr auto shader = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const auto counts = capture::proven_counts();
    D3D12_RESOURCE_DESC desc{}; desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 64; desc.Height = 48; desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R32_TYPELESS; desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    const auto properties = heap(D3D12_HEAP_TYPE_DEFAULT);
    ComPtr<ID3D12Resource> depth;
    check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
      nullptr, IID_PPV_ARGS(&depth)), "latched depth");
    const auto source = native(depth.Get()), queue = native(gpu.queue.Get());
    capture::resource_created(source, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    transition(gpu.list.Get(), depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON);
    barrier(gpu.list.Get(), depth.Get(), D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_LAYOUT_COMMON,
      D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE);
    gpu.submit(); gpu.wait(); gpu.reset();
    require(capture::proven_counts().latched == counts.latched + 1, "an executed enhanced barrier did not latch the depth texture");

    // A shader-read declaration: an enhanced copy from the proven layout.
    capture::record_diagnostic diagnostic;
    auto ticket = capture::record_preserved(native(gpu.list.Get()), source, shader, &diagnostic);
    require(ticket && diagnostic.earlier_layout && diagnostic.used_proven_state && diagnostic.enhanced_copy &&
        diagnostic.observed_layout == D3D12_BARRIER_LAYOUT_SHADER_RESOURCE && diagnostic.observed_access == D3D12_BARRIER_ACCESS_SHADER_RESOURCE,
      "a shader-read declaration of a latched texture was not copied from its SHADER_RESOURCE proof");
    gpu.submit(); gpu.wait(); gpu.reset();
    ticket = {};
    // A claim that names another layout than the proof, a declared
    // DEPTH_WRITE included: refused as conflicting, no barrier recorded.
    for (const auto claim : {D3D12_RESOURCE_STATE_DEPTH_READ, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE}) {
      require(!capture::record_preserved(native(gpu.list.Get()), source, claim, &diagnostic) && diagnostic.earlier_layout &&
          diagnostic.stage == capture::record_stage::conflicting_state, "another claim of a latched texture was copied");
    }
    require(!capture::record_preserved(native(gpu.list.Get()), source, generic::preserved(generic::depth_write), 0, &diagnostic) &&
        diagnostic.earlier_layout && diagnostic.stage == capture::record_stage::conflicting_state,
      "a declared DEPTH_WRITE was copied from another latched layout");
    // The end-of-frame copy uses the proof on its own queue (D10b).
    ticket = capture::record_preserved(native(gpu.list.Get()), source, generic::end_of_frame, queue, &diagnostic);
    require(ticket && !diagnostic.earlier_layout && diagnostic.used_proven_state && diagnostic.enhanced_copy &&
        diagnostic.observed_layout == D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, "the end-of-frame copy of a latched texture lost its proven layout");
    gpu.submit(); gpu.wait(); gpu.reset();
    ticket = {};

    // A reported list changes the proof between the copy's recording and its
    // execution: discarded. It returns to SHADER_RESOURCE, so the recorded
    // barrier stays legal.
    ComPtr<ID3D12CommandAllocator> other_allocator;
    ComPtr<ID3D12GraphicsCommandList> other_list;
    check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&other_allocator)), "latch allocator");
    check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, other_allocator.Get(), nullptr, IID_PPV_ARGS(&other_list)),
      "latch list");
    created(other_list.Get());
    const auto changed = capture::proven_counts().changed_copies;
    ticket = capture::record_preserved(native(gpu.list.Get()), source, shader, &diagnostic);
    require(ticket && diagnostic.enhanced_copy, "the latched copy was refused before its proof changed");
    barrier(other_list.Get(), depth.Get(), D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE,
      D3D12_BARRIER_ACCESS_COPY_SOURCE, D3D12_BARRIER_LAYOUT_COPY_SOURCE);
    barrier(other_list.Get(), depth.Get(), D3D12_BARRIER_ACCESS_COPY_SOURCE, D3D12_BARRIER_LAYOUT_COPY_SOURCE,
      D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE);
    check(close_list(other_list.Get()), "latch list close");
    execute(gpu.queue.Get(), other_list.Get());
    gpu.submit(); gpu.wait(); gpu.reset();
    require(capture::proven_counts().changed_copies == changed + 1, "a latched copy whose proof changed before its execution was kept");
    ticket = {};

    // Any proven layout a direct list may name is the copy's (owner ruling
    // D6-relax): the direct queue's SHADER_RESOURCE, DEPTH_STENCIL_READ for a
    // depth-read declaration, and DEPTH_STENCIL_WRITE for a declared
    // DEPTH_WRITE, each copied with enhanced barriers from exactly that layout and access.
    const auto copied_from = [&](D3D12_BARRIER_ACCESS access_before, D3D12_BARRIER_LAYOUT before, D3D12_BARRIER_ACCESS access,
        D3D12_BARRIER_LAYOUT layout, auto &&record, const char *what) {
      barrier(gpu.list.Get(), depth.Get(), access_before, before, access, layout);
      gpu.submit(); gpu.wait(); gpu.reset();
      ticket = record();
      require(ticket && diagnostic.earlier_layout && diagnostic.used_proven_state && diagnostic.enhanced_copy &&
          diagnostic.observed_layout == std::uint32_t(layout) && diagnostic.observed_access == std::uint32_t(access), what);
      gpu.submit(); gpu.wait(); gpu.reset();
      ticket = {};
    };
    copied_from(D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, D3D12_BARRIER_ACCESS_SHADER_RESOURCE,
      D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE,
      [&] { return capture::record_preserved(native(gpu.list.Get()), source, shader, &diagnostic); },
      "a shader-read declaration was not copied from a direct queue's SHADER_RESOURCE proof");
    copied_from(D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE,
      D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ,
      [&] { return capture::record_preserved(native(gpu.list.Get()), source, D3D12_RESOURCE_STATE_DEPTH_READ, &diagnostic); },
      "a depth-read declaration was not copied from its DEPTH_STENCIL_READ proof");
    copied_from(D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ,
      D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE,
      [&] { return capture::record_preserved(native(gpu.list.Get()), source, generic::preserved(generic::depth_write), 0, &diagnostic); },
      "a declared DEPTH_WRITE was not copied from its DEPTH_STENCIL_WRITE proof");

    // A list recorded before the copy's moves the layout and executes after
    // the proof, ahead of the copy's list in one ExecuteCommandLists: the
    // proof (DEPTH_STENCIL_WRITE) is stale when the copy is recorded. NGX's
    // contract and a shader-read declaration describe the call, where the
    // texture is in SHADER_RESOURCE: neither gives way to the proof, so no
    // barrier from DEPTH_STENCIL_WRITE is recorded, and the debug layer sees
    // the game's lists alone.
    check(other_allocator->Reset(), "latch allocator reset");
    check(reset_list(other_list.Get(), other_allocator.Get()), "latch list reset");
    barrier(other_list.Get(), depth.Get(), D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE,
      D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE);
    check(close_list(other_list.Get()), "latch list close");
    for (const auto &claim : {sunshine_api_contract::ngx::evaluation_input, generic::preserved(shader)}) {
      require(!capture::record_preserved(native(gpu.list.Get()), source, claim, 0, &diagnostic) && diagnostic.earlier_layout &&
          diagnostic.stage == capture::record_stage::conflicting_state,
        "a claim about the copy's call gave way to a proof an unexecuted earlier list overtakes");
    }
    check(close_list(gpu.list.Get()), "latch copy list close");
    {
      ID3D12CommandList *lists[] {other_list.Get(), gpu.list.Get()};
      gpu.queue->ExecuteCommandLists(2, lists);
    }
    gpu.wait(); gpu.reset();
    {
      capture::proven_state proven;
      require(capture::last_proven_state(source, queue, proven) && proven.enhanced &&
          proven.layout == D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, "the earlier list's executed barrier did not prove its layout");
    }

    // A colour source watched from its retention latches the same way, and
    // its at-call UI copy (the auxiliary policy) follows the same rule.
    texture_case image(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 4); // Retained, then left in NON_PIXEL_SHADER_RESOURCE.
    transition(gpu.list.Get(), image.source.Get(), shader, D3D12_RESOURCE_STATE_COMMON);
    barrier(gpu.list.Get(), image.source.Get(), D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_LAYOUT_COMMON,
      D3D12_BARRIER_ACCESS_SHADER_RESOURCE, D3D12_BARRIER_LAYOUT_SHADER_RESOURCE);
    gpu.submit(); gpu.wait(); gpu.reset();
    require(capture::proven_counts().latched == counts.latched + 2, "an executed enhanced barrier did not latch the watched source");
    auto input = image.input;
    auto local = capture::record_local_texture(native(gpu.list.Get()), input, &diagnostic, capture::auxiliary_state_policy(input));
    require(bool(local) && diagnostic.earlier_layout && diagnostic.enhanced_copy &&
        diagnostic.observed_layout == D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, "a watched source's declaration was not copied from its proof");
    capture::finish_diagnostic_texture(local, true);
    gpu.submit(); gpu.wait();
    capture::diagnostic_texture pixels;
    require(capture::acquire_local_texture(local, queue, pixels) == capture::status::ready, "the latched UI copy was not readable");
    pixels = {};
    capture::release_diagnostic_texture(local); local = {};
    gpu.reset();
    // An at-call UI declaration that names another state refuses the copy:
    // a proof never overrides a claim about the call, which it may predate.
    input.native_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    require(!capture::record_local_texture(native(gpu.list.Get()), input, &diagnostic, capture::auxiliary_state_policy(input)) &&
        diagnostic.earlier_layout && diagnostic.stage == capture::record_stage::conflicting_state,
      "an at-call UI declaration of another state gave way to the watched source's proof");

    // A depth clear after an enhanced barrier on its list proves the
    // DEPTH_STENCIL_WRITE layout, never a legacy DEPTH_WRITE: the end-of-frame
    // copy then records enhanced barriers on it (the debug layer checks the
    // legacy interop). A later list that only clears it keeps that layout.
    ComPtr<ID3D12Resource> cleared;
    check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
      nullptr, IID_PPV_ARGS(&cleared)), "cleared latched depth");
    const auto cleared_source = native(cleared.Get());
    capture::resource_created(cleared_source, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    ComPtr<ID3D12DescriptorHeap> views;
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{}; heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV; heap_desc.NumDescriptors = 1;
    check(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views)), "latched clear DSV heap");
    D3D12_DEPTH_STENCIL_VIEW_DESC view{}; view.Format = DXGI_FORMAT_D32_FLOAT; view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    gpu.device->CreateDepthStencilView(cleared.Get(), &view, views->GetCPUDescriptorHandleForHeapStart());
    const auto clear = [&] {
      capture::observe_depth_clear(native(gpu.list.Get()), cleared_source);
      gpu.list->ClearDepthStencilView(views->GetCPUDescriptorHandleForHeapStart(), D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, nullptr);
    };
    const auto copied_enhanced = [&](const char *what) {
      capture::proven_state proven;
      require(capture::last_proven_state(cleared_source, queue, proven) && proven.enhanced &&
          proven.layout == D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE && proven.access == D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE, what);
      ticket = capture::record_preserved(native(gpu.list.Get()), cleared_source, generic::end_of_frame, queue, &diagnostic);
      require(ticket && diagnostic.used_proven_state && diagnostic.enhanced_copy &&
          diagnostic.observed_layout == D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE, what);
      gpu.submit(); gpu.wait(); gpu.reset();
      ticket = {};
    };
    transition(gpu.list.Get(), cleared.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON);
    barrier(gpu.list.Get(), cleared.Get(), D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_LAYOUT_COMMON,
      D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE);
    clear();
    gpu.submit(); gpu.wait(); gpu.reset();
    copied_enhanced("a depth clear after an enhanced barrier did not keep the enhanced DEPTH_STENCIL_WRITE layout for the end-of-frame copy");
    clear();
    gpu.submit(); gpu.wait(); gpu.reset();
    copied_enhanced("a later clear-only list did not keep the enhanced layout of the texture's proof");

    // A destroyed latched texture (depth_addon's destroy_resource) is
    // forgotten with its latch before the table next holds a texture, so it
    // takes no place and never loses a latch.
    {
      ComPtr<ID3D12Resource> doomed, next;
      check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
        nullptr, IID_PPV_ARGS(&doomed)), "destroyed latched depth");
      capture::resource_created(native(doomed.Get()), D3D12_RESOURCE_STATE_DEPTH_WRITE);
      transition(gpu.list.Get(), doomed.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON);
      barrier(gpu.list.Get(), doomed.Get(), D3D12_BARRIER_ACCESS_COMMON, D3D12_BARRIER_LAYOUT_COMMON,
        D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ);
      gpu.submit(); gpu.wait(); gpu.reset();
      const auto latched = capture::proven_counts();
      capture::resource_destroyed(sunshine_native_identity::resource_cookie(doomed.Get()));
      check(gpu.device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
        nullptr, IID_PPV_ARGS(&next)), "depth created after a destruction");
      capture::resource_created(native(next.Get()), D3D12_RESOURCE_STATE_DEPTH_WRITE);
      const auto forgotten = capture::proven_counts();
      require(forgotten.latched + 1 == latched.latched && forgotten.tracked == latched.tracked && !forgotten.latch_lost,
        "a destroyed latched texture was not forgotten with its latch before the next one was tracked");
    }

    const auto after = capture::proven_counts();
    require(after.earlier_copied >= counts.earlier_copied + 6 && after.earlier_refused >= counts.earlier_refused + 7 && !after.latch_lost,
      "the latch's copies and refusals were not counted");
    destroyed(other_list.Get()); capture::command_destroyed(native(other_list.Get()));
    capture::poll();
    gpu.check_debug_errors();
    std::printf("PASS enhanced-layout latch: executed enhanced barriers latch a tracked depth texture and a watched source; their "
      "claims are copied with enhanced barriers from whichever layout the proof names (discarded when it changed), any claim "
      "of another layout refused, a stale proof included; a depth clear keeps an enhanced layout for the end-of-frame copy%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }

  void auxiliary_consumer_replay_and_discard(fixture &gpu) {
    consumer_fixture consumer(gpu);
    texture_case image(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
    const auto capture_ready = [&] {
      auto ticket = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input);
      require(bool(ticket), "auxiliary replay source capture");
      capture::finish_diagnostic_texture(ticket, true); gpu.submit(); gpu.wait(); gpu.reset(); return ticket;
    };
    const auto copy = [&](const capture::diagnostic_ticket &ticket) {
      return capture::copy_diagnostic_texture(native(consumer.list.Get()), native(gpu.foreign_queue.Get()), ticket,
        native(target.Get()), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    };
    auto discarded = capture_ready(); require(copy(discarded), "auxiliary discarded consumer setup");
    std::weak_ptr<const capture::texture_reference> discarded_lifetime = discarded.ownership;
    capture::release_diagnostic_texture(discarded); discarded = {};
    check(close_list(consumer.list.Get()), "unsubmitted consumer close"); consumer.reset(); capture::poll();
    capture::testing::settle_storage_releases(); // Released on a pool thread.
    require(discarded_lifetime.expired(), "unsubmitted consumer Reset invented an unretirable GPU fence");

    auto ticket = capture_ready(); require(copy(ticket), "auxiliary replay consumer setup");
    consumer.submit(); consumer.wait();
    std::weak_ptr<const capture::texture_reference> retained = ticket.ownership;
    capture::diagnostic_texture pixels;
    execute(gpu.foreign_queue.Get(), consumer.list.Get()); consumer.wait();
    require(capture::acquire_diagnostic_texture(ticket, pixels) == capture::status::ready,
      "same-queue replay of immutable auxiliary reads was rejected"); pixels = {};
    execute(gpu.queue.Get(), consumer.list.Get()); gpu.wait();
    require(capture::acquire_diagnostic_texture(ticket, pixels) == capture::status::failed &&
      pixels.failure == capture::capture_failure::consumer_queue_changed,
      "auxiliary consumer replay on a different queue did not invalidate the source"); pixels = {};
    capture::release_diagnostic_texture(ticket); ticket = {}; capture::poll();
    require(!retained.expired(), "closed consumer recording was released while it could still replay");
    consumer.reset(); capture::poll(); capture::testing::settle_storage_releases();
    require(retained.expired(), "retired replay consumer did not release its source");

    ticket = capture_ready(); require(copy(ticket), "queue retirement consumer setup");
    consumer.submit(); consumer.wait();
    capture::retire_queue(native(gpu.foreign_queue.Get()));
    require(capture::acquire_diagnostic_texture(ticket, pixels) == capture::status::failed &&
      pixels.failure == capture::capture_failure::queue_retired, "retired auxiliary consumer queue remained available");
    pixels = {}; capture::release_diagnostic_texture(ticket); ticket = {}; consumer.reset(); capture::poll();
    capture::observe_queue(native(gpu.foreign_queue.Get())); capture::poll();
    std::puts("PASS auxiliary consumer discard, same-queue replay, cross-queue replay rejection and queue retirement");
  }
  // declared: the source's declared view format (Streamline
  // Resource.nativeFormat), which resolves a typeless allocation's snapshot.
  void captured_mutation(fixture &gpu, DXGI_FORMAT format, unsigned bpp,
      DXGI_FORMAT snapshot_format = DXGI_FORMAT_UNKNOWN, DXGI_FORMAT declared = DXGI_FORMAT_UNKNOWN) {
    if (snapshot_format == DXGI_FORMAT_UNKNOWN) snapshot_format = format;
    if (snapshot_format != format && gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    texture_case image(gpu, format, bpp);
    image.input.resource.native_format = declared;
    auto wrong = image.input; wrong.native_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    capture::record_diagnostic diagnostic;
    require(!capture::record_diagnostic_texture(native(gpu.list.Get()), wrong, &diagnostic) &&
      diagnostic.result == capture::status::conflicting_state && diagnostic.observed && !diagnostic.blocked &&
      diagnostic.native_state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS &&
      diagnostic.observed_state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE && diagnostic.recording_cookie,
      "wrong declared UAV state accepted or rejection lost the observed state");
    auto ticket = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input, &diagnostic);
    if (!ticket) { std::fprintf(stderr, "record result=%s stage=%s\n", capture::name(diagnostic.result), capture::name(diagnostic.stage)); }
    require(bool(ticket), "typed diagnostic copy not recorded");
    require(diagnostic.format == unsigned(format), "snapshot normalization changed original source diagnostic format");
    capture::diagnostic_texture snapshot;
    require(capture::acquire_diagnostic_texture(ticket, snapshot) == capture::status::recorded && !snapshot.texture, "unsubmitted texture exposed");
    transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    image.copy(gpu, 1);
    transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    auto after_mutation = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input);
    require(bool(after_mutation), "state restoration prevented later capture");
    capture::finish_diagnostic_texture(after_mutation, true);
    capture::finish_diagnostic_texture(ticket, true);
    gate held(gpu.device.Get(), gpu.queue.Get()); held.arm();
    gpu.submit();
    const auto start = sunshine_game3d_fixture::game_clock::wall_now();
    require(capture::acquire_diagnostic_texture(ticket, snapshot) == capture::status::submitted && !snapshot.texture, "pending copy exposed");
    returned_while_gated(held, start, "acquire", "acquire waited for GPU");
    gpu.reset(); // Different allocator: retirement is not GPU completion.
    require(capture::acquire_diagnostic_texture(ticket, snapshot) == capture::status::submitted, "reset assumed GPU completion");
    held.open(); gpu.wait();
    require(capture::acquire_diagnostic_texture(ticket, snapshot) == capture::status::ready, "completed immutable copy not ready");
    image.verify_host(gpu, snapshot, 0, nullptr, snapshot_format);
    capture::diagnostic_texture changed;
    require(capture::acquire_diagnostic_texture(after_mutation, changed) == capture::status::ready, "later capture unavailable");
    image.verify_host(gpu, changed, 1, nullptr, snapshot_format); // The snapshot must not interfere with the game's later write.
    capture::release_diagnostic_texture(after_mutation); changed = {}; after_mutation = {};
    capture::release_diagnostic_texture(ticket);
    capture::diagnostic_texture released;
    require(capture::acquire_diagnostic_texture(ticket, released) == capture::status::stale, "released ticket resurrected");
    image.verify_host(gpu, snapshot, 0, nullptr, snapshot_format); // Existing consumer lease remains valid.
    snapshot = {}; ticket = {}; capture::poll();
    if (snapshot_format != format) gpu.check_debug_errors();
    std::printf("PASS source format %u->%u: immutable RGB/alpha bytes, crop, typed shared D3D11 host, state guard, nonblocking retirement\n",
      unsigned(format), unsigned(snapshot_format));
  }
  void retired_storage_reuse(fixture &gpu) {
    texture_case image(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    consumer_fixture consumer(gpu);
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
    readback actual(gpu, target.Get());
    // The host can acknowledge opening a dump before its own readback retires.
    // Its COM reference is invisible to addon shared_ptr ownership, so an
    // exported allocation must remain immutable after all addon leases expire.
    auto exported = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input);
    require(bool(exported), "immutable exported capture setup");
    capture::finish_diagnostic_texture(exported, true); gpu.submit(); gpu.wait(); gpu.reset();
    capture::diagnostic_texture original;
    require(capture::acquire_diagnostic_texture(exported, original) == capture::status::ready, "exported capture unavailable");
    ComPtr<ID3D11Texture2D> host_pixels;
    check(gpu.host1->OpenSharedResource1(reinterpret_cast<HANDLE>(original.shared_handle), IID_PPV_ARGS(&host_pixels)), "host opens before ack");
    std::weak_ptr<const capture::texture_reference> exported_owner = exported.ownership;
    capture::release_diagnostic_texture(exported); exported = {}; original.ownership = {}; capture::poll();
    capture::testing::settle_storage_releases(); // Released on a pool thread.
    require(exported_owner.expired(), "exported snapshot was cached for unsafe overwrite after host ack");
    std::weak_ptr<const capture::texture_reference> storage;
    std::uint64_t previous_id{};
    for (unsigned frame = 0; frame != 8; ++frame) {
      if (frame) {
        transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        image.copy(gpu, frame % 2);
        transition(gpu.list.Get(), image.source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      }
      auto ticket = capture::record_local_texture(native(gpu.list.Get()), image.input);
      require(bool(ticket) && ticket.id != previous_id, "reused storage kept a stale capture identity");
      if (frame) require(ticket.ownership == storage.lock(), "retired matching storage was allocated again");
      capture::finish_diagnostic_texture(ticket, true); gpu.submit(); gpu.wait(); gpu.reset();
      capture::diagnostic_texture pixels;
      require(capture::acquire_diagnostic_texture(ticket, pixels) == capture::status::ready, "reused capture unavailable");
      require(!pixels.shared_handle, "reusable local pixels exposed an unsafe IPC handle");
      require(capture::copy_diagnostic_texture(native(consumer.list.Get()), native(gpu.foreign_queue.Get()),
        ticket, native(target.Get()), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), "reused local snapshot copy unavailable");
      actual.record(consumer.list.Get(), target.Get()); consumer.submit(); consumer.wait(); consumer.reset();
      actual.verify(image.width, image.height, image.bpp, frame % 2);
      image.verify_host(gpu, original, 0, host_pixels.Get());
      storage = ticket.ownership; previous_id = ticket.id;
      capture::release_diagnostic_texture(ticket); ticket = {}; pixels = {}; capture::poll();
      require(storage.use_count() == 1, "retired capture did not retain exactly one cache owner");
    }
    // Dump 3D copies never take or evict an idle live cache: they fill the
    // pool until it is exhausted, and the cache is the next snapshot's storage.
    std::vector<capture::diagnostic_ticket> dumps;
    for (;;) {
      capture::record_diagnostic failure;
      auto dump = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input, &failure);
      require(!storage.expired(), "a Dump 3D copy evicted an idle live snapshot cache");
      if (!dump) { require(failure.result == capture::status::exhausted, "dump copy failed before the pool was exhausted"); break; }
      dumps.push_back(std::move(dump));
    }
    require(!dumps.empty(), "no dump copy fitted beside the idle live cache");
    for (auto &dump : dumps) { capture::release_diagnostic_texture(dump); capture::finish_diagnostic_texture(dump, true); }
    // No poll here: it ages idle storage on wall-clock time, and the dump
    // allocations above may take long enough to release the cache.
    check(close_list(gpu.list.Get()), "discarded dump recording close"); gpu.reset(); dumps.clear();
    auto reused = capture::record_local_texture(native(gpu.list.Get()), image.input);
    require(bool(reused) && reused.ownership == storage.lock(), "live cache was not reused after the dump copies");
    capture::finish_diagnostic_texture(reused, true); gpu.submit(); gpu.wait(); gpu.reset();
    capture::release_diagnostic_texture(reused); reused = {}; capture::poll();
    // Idle live storage is released 2 s after its last snapshot retired, not before.
    require(!storage.expired(), "recently idle live storage was released");
    capture::testing::age_idle_storage(2000); capture::poll(); capture::testing::settle_storage_releases();
    require(storage.expired(), "idle live storage was kept past 2 s");
    std::puts("PASS local snapshot reuse with fresh IDs/exact pixels; exported pixels stay immutable after host ack; "
      "dump copies never evict idle live storage, which is released after 2 s idle");
  }
  // A confirmed FG Off keeps the FG copies published after the shown copy as
  // the viewport's ordinary source (retire_source, retired_fg_copy). Such a
  // kept copy gives its storage up before a live copy goes without copy-out
  // storage: a copy of the viewport recorded while the render queue reads,
  // submitted once Present moved to another queue, is copied out at its
  // submission into the kept copy's storage of its shape when no idle slot
  // holds any (U-C1b), and so is readable there before its recording's
  // Reset. The kept copy, completed and read by nothing, is the completed
  // fallback beneath that pending copy, so the idle sweep keeps it. Until
  // 11-01 it kept its storage and the live copy went without (seed
  // dda773a575be6561 at frame 91: copy_out taken=0, unstored=2). Last before
  // device_release: it leaves an epoch of Streamline copies behind.
  void copy_out_takes_retired_fg_storage(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    // A shape no other case caches storage for.
    texture_case fg_depth(gpu, DXGI_FORMAT_R32_FLOAT, 4, D3D12_RESOURCE_FLAG_NONE, true, 1, 1, 44, 28);
    texture_case sr_depth(gpu, DXGI_FORMAT_R32_FLOAT, 4, D3D12_RESOURCE_FLAG_NONE, true, 1, 1, 44, 28);
    gpu.submit(); gpu.wait(); gpu.reset();
    constexpr std::uint64_t epoch = 86;
    const auto fg_id = sunshine_scene_depth::fg_source_id(0);
    capture::record_diagnostic diagnostic;
    capture::packet packet;
    capture::capture_diagnostic acquired;
    const auto present = [&](ID3D12CommandQueue *queue, std::uint64_t index) {
      capture::acquire(native(queue), index, packet, &acquired);
      packet = {};
    };
    const auto counts = [] { return capture::proven_counts(); };
    const auto record = [&](texture_case &image, std::uint64_t source_id, std::uint64_t sequence) {
      auto value = image.input;
      value.provider = sunshine_scene_depth::provider_kind::streamline;
      value.epoch = epoch; value.source_id = source_id; value.viewport = 0; value.sequence = sequence;
      value.frame_generation_input = source_id == fg_id;
      value.valid_until = sunshine_scene_depth::lifetime::until_evaluation; value.force_snapshot = false;
      value.source_present_generation = capture::source_present_generation(value.source);
      value.proof = sunshine_scene_depth::state_proof::sdk_contract; value.tick = fixture_clock().now();
      const auto ticket = capture::nominate_evaluation(native(gpu.list.Get()), value, UINT64_MAX, &diagnostic);
      require(ticket && diagnostic.result == capture::status::recorded, "retired FG storage: a copy was refused");
      capture::finish(ticket, true);
      return ticket;
    };
    // The render queue presents and reads its own copies, past the source
    // age of any copy read elsewhere: no copy takes copy-out storage.
    present(gpu.queue.Get(), 13100);
    fixture_clock().hitch(sunshine_freshness::source_age_ms + 20);
    // DLSS-G's copy of viewport 0, executed, completed and Reset; then a
    // confirmed FG Off keeps it as the viewport's ordinary source.
    const auto fg = record(fg_depth, fg_id, 1);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::retire_source(sunshine_scene_depth::provider_kind::streamline, epoch, fg_id, 0, true);
    // The viewport's next SR copy, recorded while the render queue reads.
    const auto live = record(sr_depth, 0, 2);
    require(!capture::testing::holds_copy_out_storage(live), "retired FG storage: the live copy took copy-out storage at its record");
    const auto made = counts().copied_out, taken = counts().copy_out_taken, unstored = counts().copy_out_unstored;
    // Present moves to another queue; the copy is submitted on the render queue.
    present(gpu.foreign_queue.Get(), 13101);
    gpu.submit(); gpu.wait(); // Executed, completed, never Reset.
    require(counts().copy_out_unstored == unstored && counts().copy_out_taken == taken + 1 && counts().copied_out == made + 1,
      "retired FG storage: a live copy went without copy-out storage while a copy FG Off kept held storage of its shape");
    require(capture::acquire(native(gpu.foreign_queue.Get()), 13102, packet, &acquired) && packet.pixel_ready &&
        packet.capture_id == live,
      "retired FG storage: the live copy was unreadable on the new presenting queue before its recording's Reset");
    require(fg != live, "retired FG storage: the kept copy and the live copy share an id");
    packet = {};
    gpu.reset();
    // The viewport's source 0 cannot be retired (retire_source takes no
    // source 0): its association with the foreign queue ends once it made
    // no evaluation for the association window, so device_release finds the
    // queue unowned, as after the cases before.
    capture::frame_generation_restored(epoch, 0);
    const auto decision_tick = fixture_clock().now();
    fixture_clock().hitch(sunshine_freshness::association_ms + 20);
    require(capture::provider_active(native(gpu.foreign_queue.Get()), decision_tick),
      "retired FG storage: the association ended on another clock read than its Present's decisions");
    require(!capture::provider_active(native(gpu.foreign_queue.Get()), fixture_clock().now()),
      "retired FG storage: the foreign queue stayed associated past the association window");
    capture::poll();
    gpu.check_debug_errors();
    std::puts("PASS a copy FG Off kept gives its storage up for a live copy's copy-out, which is readable on the new "
      "presenting queue before its recording's Reset");
  }
  // F63 through acquire (the second fix review of 11-01). FG on: Present
  // runs on another queue (DLSS-G's), so a frame's FG tag copy recorded at
  // its call on the render queue keeps its call's stamp (PD9). DLSS-G then
  // presents the earlier frame's three generated Presents (MFG 4x), the
  // frame's own SR evaluation begins, and DLSS-G's evaluation of the frame
  // (frame_generation_evaluated) anchors its window at its real Present. At
  // that real Present and its three generated Presents, acquire's decision
  // names the copy's stamp as the presenting floor (presenting_floor), so the
  // display holds that copy as the frame's own (own_frame) however long the
  // frame took; at the Present after them it names none. Until F63
  // (b5b34ef0) acquire took the newest evaluation's ordinal, the SR
  // evaluation's, above the copy's stamp, and after a hitch of the source age
  // those generated Presents were mono. The seam rows call presenting_floor()
  // directly, so only this row fails if acquire's call site goes back.
  void acquire_presenting_floor(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    // A shape no other case caches storage for.
    texture_case fg_depth(gpu, DXGI_FORMAT_R32_FLOAT, 4, D3D12_RESOURCE_FLAG_NONE, true, 1, 1, 52, 36);
    gpu.submit(); gpu.wait(); gpu.reset();
    constexpr std::uint64_t epoch = 87;
    constexpr std::uint32_t generated = 3;
    const auto fg_id = sunshine_scene_depth::fg_source_id(0);
    const auto foreign = native(gpu.foreign_queue.Get());
    capture::record_diagnostic diagnostic;
    capture::packet packet;
    capture::acquisition_decision decision;
    capture::capture_diagnostic acquired;
    std::uint64_t index = 14100;
    // A Present on DLSS-G's queue: the add-on's present() at its start, then
    // its acquisition.
    const auto floor_at_present = [&] {
      capture::present(foreign, generated);
      capture::acquire(foreign, ++index, packet, decision, &acquired);
      packet = {};
      return decision.presenting_floor;
    };
    floor_at_present();
    // The frame's FG tag call: its evaluation begins and its copy is recorded
    // on the render queue at the call.
    const auto stamp = capture::next_present_ordinal();
    capture::begin_evaluation(epoch, 1, 0, sunshine_scene_depth::provider_kind::streamline, fg_id);
    auto value = fg_depth.input;
    value.provider = sunshine_scene_depth::provider_kind::streamline;
    value.epoch = epoch; value.source_id = fg_id; value.viewport = 0; value.sequence = 1;
    value.frame_generation_input = true;
    value.valid_until = sunshine_scene_depth::lifetime::until_evaluation; value.force_snapshot = false;
    value.source_present_generation = capture::source_present_generation(value.source);
    value.proof = sunshine_scene_depth::state_proof::sdk_contract; value.tick = fixture_clock().now();
    const auto ticket = capture::nominate_evaluation(native(gpu.list.Get()), value, UINT64_MAX, &diagnostic);
    require(ticket && diagnostic.result == capture::status::recorded, "F63 acquire floor: the FG copy was refused");
    capture::finish(ticket, true);
    gpu.submit(); gpu.wait();
    require(!capture::testing::submitted_present(ticket),
      "F63 acquire floor: the FG copy submitted on the render queue, which no longer presents, took its submission's stamp (PD9)");
    // The earlier frame's generated Presents.
    for (unsigned i = 0; i != generated; ++i) floor_at_present();
    // The frame's own SR evaluation, then DLSS-G's evaluation of the frame.
    capture::begin_evaluation(epoch, 2, 0, sunshine_scene_depth::provider_kind::streamline, 0);
    capture::frame_generation_evaluated(epoch);
    for (unsigned i = 0; i <= generated; ++i) {
      const auto floor = floor_at_present();
      if (floor != stamp)
        throw std::runtime_error("F63 acquire floor: at the frame's " + std::string(i ? "generated" : "real") +
          " Present " + std::to_string(i) + " acquire's presenting floor was " + std::to_string(floor) +
          ", not the frame's FG copy's stamp " + std::to_string(stamp) +
          " (the frame's own SR evaluation followed the earlier frame's generated Presents)");
    }
    require(!floor_at_present(), "F63 acquire floor: a Present after the frame's generated Presents still presented it");
    gpu.reset();
    capture::frame_generation_restored(epoch, 0);
    capture::poll();
    gpu.check_debug_errors();
    std::puts("PASS F63 through acquire: an FG frame's call-stamped copy is the presenting floor at its real and generated "
      "Presents after its own SR evaluation, and no floor after them");
  }
  void replay_and_cancel(fixture &gpu) {
    // Dump copies never evict live caches: age out those of earlier cases so
    // this case fills the whole pool.
    capture::testing::age_idle_storage(2000); capture::poll();
    texture_case image(gpu, DXGI_FORMAT_R8_UNORM, 1);
    gpu.submit(); gpu.wait(); gpu.reset(); // Initial upload is not part of the replayed recording.
    auto ticket = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input); require(bool(ticket), "replay capture");
    capture::finish_diagnostic_texture(ticket, true); gpu.submit(); gpu.wait();
    capture::diagnostic_texture snapshot;
    require(capture::acquire_diagnostic_texture(ticket, snapshot) == capture::status::submitted, "replayable closed recording exposed");
    execute(gpu.queue.Get(), gpu.list.Get()); gpu.wait();
    require(capture::acquire_diagnostic_texture(ticket, snapshot) == capture::status::failed && snapshot.failure == capture::capture_failure::replay,
      "replayed snapshot accepted");
    gpu.reset(); capture::release_diagnostic_texture(ticket); ticket = {}; capture::poll();
    std::vector<capture::diagnostic_ticket> pending;
    for (unsigned i = 0; i != 32; ++i) {
      auto next = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input);
      require(bool(next), "auxiliary pool filled before own 32-slot limit"); pending.push_back(std::move(next));
    }
    capture::record_diagnostic failure;
    require(!capture::record_diagnostic_texture(native(gpu.list.Get()), image.input, &failure) && failure.result == capture::status::exhausted,
      "auxiliary pool exceeded bound");
    for (auto &next : pending) { capture::release_diagnostic_texture(next); capture::finish_diagnostic_texture(next, true); }
    check(close_list(gpu.list.Get()), "discarded recording close"); gpu.reset(); pending.clear(); capture::poll();
    auto recovered = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input); require(bool(recovered), "canceled pool did not recover");
    capture::finish_diagnostic_texture(recovered, false);
    require(capture::acquire_diagnostic_texture(recovered, snapshot) == capture::status::failed, "failed API call accepted");
    capture::release_diagnostic_texture(recovered); check(close_list(gpu.list.Get()), "canceled final close"); gpu.reset(); recovered = {}; capture::poll();
    std::puts("PASS replay rejection, canceled discarded recording, independent bounded pool and failed API result");
  }
  // A ReShade runtime's immediate list, registered as observe_present does it
  // at the start of every Present.
  struct runtime_list_fixture {
    fixture &gpu;
    ComPtr<ID3D12CommandAllocator> allocator, spare;
    ComPtr<ID3D12GraphicsCommandList> list;
    explicit runtime_list_fixture(fixture &value): gpu(value) {
      check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "runtime allocator");
      check(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&spare)), "runtime spare allocator");
      check(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
        "runtime list");
      present();
    }
    ~runtime_list_fixture() { capture::observe_list_event(native(list.Get()), capture::list_event::destroyed); }
    void present() {
      capture::observe_present(native(list.Get()), native(gpu.queue.Get()), native(list.Get()));
    }
    // ReShade submits its list at Present and resets it right after.
    void submit() {
      check(list->Close(), "runtime list close");
      ID3D12CommandList *values[]{list.Get()};
      gpu.queue->ExecuteCommandLists(1, values);
    }
    void reset() {
      check(spare->Reset(), "runtime allocator reset");
      check(list->Reset(spare.Get(), nullptr), "runtime list reset");
      std::swap(allocator, spare); capture::poll();
    }
  };

  void local_view_lease(fixture &gpu) {
    // Direct binding: the leased snapshot is read in place on the runtime's
    // immediate list, kept until that submission's fence, and returned to
    // COMMON by end_local_views. Every other case falls back to the copy.
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    runtime_list_fixture runtime(gpu);
    consumer_fixture game(gpu);
    texture_case image(gpu, DXGI_FORMAT_R10G10B10A2_UNORM, 4);
    auto local = capture::record_local_texture(native(gpu.list.Get()), image.input);
    auto shared = capture::record_diagnostic_texture(native(gpu.list.Get()), image.input);
    require(local && shared, "lease snapshot setup");
    const auto list = native(runtime.list.Get());
    const auto queue = native(gpu.queue.Get());
    capture::local_view view;
    capture::consumer_diagnostic diagnostic;
    require(!capture::lease_local_view(list, queue, local, DXGI_FORMAT_R10G10B10A2_UNORM, view, &diagnostic) && !view.view,
      "an unsubmitted, unfinished snapshot was leased");
    gpu.submit();
    capture::finish_diagnostic_texture(local, true);
    capture::finish_diagnostic_texture(shared, true);
    gate delayed(gpu.device.Get(), gpu.queue.Get());
    require(!capture::lease_local_view(native(game.list.Get()), queue, local, DXGI_FORMAT_R10G10B10A2_UNORM, view, &diagnostic) &&
        diagnostic.result == capture::consumer_status::observer_not_ready,
      "a list other than the registered immediate list took a lease");
    require(!capture::lease_local_view(list, queue, shared, DXGI_FORMAT_R10G10B10A2_UNORM, view, &diagnostic),
      "a shared dump snapshot was leased for local reads");
    require(!capture::lease_local_view(list, native(gpu.foreign_queue.Get()), local, DXGI_FORMAT_R10G10B10A2_UNORM, view, &diagnostic),
      "a snapshot produced on another queue was leased");
    require(!capture::lease_local_view(list, queue, local, DXGI_FORMAT_R10G10B10A2_TYPELESS, view, &diagnostic) &&
        !capture::lease_local_view(list, queue, local, DXGI_FORMAT_R8G8B8A8_UNORM, view, &diagnostic),
      "a typeless or incompatible view format was leased");
    require(capture::lease_local_view(list, queue, local, DXGI_FORMAT_R10G10B10A2_UNORM, view, &diagnostic) &&
        diagnostic.result == capture::consumer_status::ready && view.view && view.resource && view.capture_id == local.id &&
        view.width == image.width && view.height == image.height && view.format == DXGI_FORMAT_R10G10B10A2_UNORM &&
        view.view_format == DXGI_FORMAT_R10G10B10A2_UNORM, "a submitted same-queue local snapshot was not leased");
    capture::local_view again;
    require(capture::lease_local_view(list, queue, local, DXGI_FORMAT_R10G10B10A2_UNORM, again) &&
        again.view == view.view && again.resource == view.resource, "a repeated lease did not reuse the cached view");
    require(!capture::lease_local_view(list, queue, local, DXGI_FORMAT_R10G10B10A2_TYPELESS, again),
      "a repeated lease changed its view format within one recording");
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R10G10B10A2_UNORM);
    require(!capture::copy_local_texture(list, queue, local, native(target.Get()), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
        &diagnostic, true), "a leased snapshot was also copied in its lease's recording");
    // The view is a real SRV descriptor: copy it into a shader-visible heap.
    ComPtr<ID3D12DescriptorHeap> visible;
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; heap_desc.NumDescriptors = 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&visible)), "shader-visible heap");
    gpu.device->CopyDescriptorsSimple(1, visible->GetCPUDescriptorHandleForHeapStart(),
      D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(view.view)}, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    // Read the leased storage in place: it is in the shader-resource state.
    auto *leased = reinterpret_cast<ID3D12Resource *>(view.resource);
    readback actual(gpu, leased);
    transition(runtime.list.Get(), leased, sampled, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION from{}, to{};
    from.pResource = leased; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    to.pResource = actual.bytes.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint = actual.footprint;
    runtime.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    transition(runtime.list.Get(), leased, D3D12_RESOURCE_STATE_COPY_SOURCE, sampled);
    capture::end_local_views(list);
    std::weak_ptr<const capture::texture_reference> storage = local.ownership;
    capture::release_diagnostic_texture(local); local = {};
    capture::release_diagnostic_texture(shared); shared = {};
    view = {}; again = {};
    runtime.submit(); gpu.reset(); capture::poll();
    require(!storage.expired(), "lease bookkeeping lost its storage");
    // Still leased: the producing slot must not be reused while the submitted
    // read is pending, so the next capture takes new storage. (This test runs
    // before any other local R10 capture, so the pool holds no other match.)
    auto pending = capture::record_local_texture(native(gpu.list.Get()), image.input);
    require(bool(pending) && pending.ownership != storage.lock(), "a leased snapshot's storage was reused before its fence");
    capture::finish_diagnostic_texture(pending, false);
    capture::release_diagnostic_texture(pending); pending = {};
    delayed.open(); gpu.wait(); actual.verify(image.width, image.height, 4);
    runtime.reset(); runtime.present(); capture::poll();
    // Retired by the fence (the open recording still owns the pending slot):
    // the leased storage is reusable again.
    auto retired = capture::record_local_texture(native(gpu.list.Get()), image.input);
    require(bool(retired) && retired.ownership == storage.lock(), "a fenced lease kept its storage leased");
    capture::finish_diagnostic_texture(retired, false);
    capture::release_diagnostic_texture(retired); retired = {};
    check(close_list(gpu.list.Get()), "lease producer close"); execute(gpu.queue.Get(), gpu.list.Get()); gpu.wait(); gpu.reset();
    runtime.submit(); gpu.wait(); runtime.reset();
    gpu.check_debug_errors();
    std::puts("PASS direct binding: same-queue local snapshot leased in place with its SRV, kept past release until the fence, transitions back at end; other lists, queues, shared tickets, formats and copies fall back");
  }

  void unlocked_allocation(fixture &gpu) {
    // New snapshot storage is allocated without the capture lock, and the
    // attempt repeats every admission check before it publishes.
    texture_case image(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    gpu.submit(); gpu.wait(); gpu.reset();
    struct context {
      bool lock_free{}, closed{};
      std::uint64_t list{};
      bool close_recording{};
    } state;
    state.list = native(gpu.list.Get());
    const auto hook = [](void *value) {
      auto &state = *static_cast<context *>(value);
      // Another thread takes the capture lock while this one allocates.
      auto other = std::async(std::launch::async, [] { return capture::active(); });
      state.lock_free = other.wait_for(std::chrono::seconds(2)) == std::future_status::ready && other.get();
      if (state.close_recording) {
        // The recording ends while the storage is being made.
        capture::observe_list_event(state.list, capture::list_event::closed);
        state.closed = true;
      }
    };
    // Runs first: the empty pool must allocate this storage.
    capture::testing::set_allocation_hook(hook, &state);
    auto first = capture::record_local_texture(native(gpu.list.Get()), image.input);
    capture::testing::set_allocation_hook(nullptr, nullptr);
    require(bool(first) && state.lock_free, "storage allocation held the capture lock or failed");
    capture::finish_diagnostic_texture(first, false); capture::release_diagnostic_texture(first); first = {};
    // A recording closed during the unlocked allocation is rejected on
    // re-validation; nothing is published or recorded.
    texture_case other(gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, 8);
    gpu.submit(); gpu.wait(); gpu.reset();
    state.close_recording = true; state.lock_free = false;
    capture::record_diagnostic rejected;
    capture::testing::set_allocation_hook(hook, &state);
    auto stale = capture::record_local_texture(native(gpu.list.Get()), other.input, &rejected);
    capture::testing::set_allocation_hook(nullptr, nullptr);
    require(state.closed && state.lock_free && !stale && rejected.stage == capture::record_stage::recording_closed,
      "a reservation published after its recording closed");
    check(gpu.list->Close(), "close re-validated recording");
    gpu.reset();
    // The prepared storage was discarded; the next attempt allocates again.
    auto fresh = capture::record_local_texture(native(gpu.list.Get()), other.input);
    require(bool(fresh), "capture after a rejected reservation");
    capture::finish_diagnostic_texture(fresh, false); capture::release_diagnostic_texture(fresh);
    check(close_list(gpu.list.Get()), "unlocked allocation close"); gpu.reset();
    gpu.check_debug_errors();
    std::puts("PASS unlocked storage allocation: the capture lock is free during allocation, re-validation rejects a closed recording");
  }

  // ReShade destroys a device once the game released its last reference
  // (destroy_device). The capture owner's sources and snapshot storage kept
  // ReShade's device proxy, so a device whose session captured depth was
  // never destroyed (the lifecycle test's former L1): a source now holds its
  // resource, never its device, and release_device waits for the GPU work of
  // the device's queues, then releases every source and snapshot of it,
  // wherever they are still held (an adapter's tag, a packet, a ticket). GPU
  // work unfinished within its bound is kept for good. Last: it releases the
  // fixture device's capture state.
  void device_release(fixture &gpu) {
    if (gpu.debug_messages) gpu.debug_messages->ClearStoredMessages();
    const auto references = [](IUnknown *value) { value->AddRef(); return value->Release(); };
    capture::observe_queue(native(gpu.queue.Get())); capture::observe_queue(native(gpu.foreign_queue.Get()));
    const auto queue_references = references(gpu.queue.Get()), foreign_references = references(gpu.foreign_queue.Get());
    auto plain = destination(gpu.device.Get(), DXGI_FORMAT_R32_FLOAT);
    const auto device_references = references(gpu.device.Get());
    auto held = capture::retain_source(native(plain.Get()));
    require(held && references(gpu.device.Get()) == device_references && references(plain.Get()) == 2,
      "a retained source referenced its device, or not its resource");

    // A depth snapshot read through a packet the consumer keeps, a local UI
    // snapshot whose ticket the caller keeps, then a depth copy whose
    // producer list waits behind a gate on the producer queue.
    consumer_fixture consumer(gpu);
    texture_case depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    texture_case color(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    gpu.submit(); gpu.wait(); gpu.reset();
    auto input = depth.input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = 191; input.source_id = 193; input.viewport = 0;
    input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
    input.source_present_generation = capture::source_present_generation(input.source);
    input.native_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.proof = sunshine_scene_depth::state_proof::sdk_contract;
    capture::record_diagnostic diagnostic;
    const auto nominate = [&](std::uint64_t sequence) {
      input.sequence = sequence; input.tick = fixture_clock().now();
      return capture::nominate_evaluation(native(gpu.list.Get()), input, UINT64_MAX, &diagnostic);
    };
    const auto first = nominate(1);
    require(first && diagnostic.result == capture::status::recorded, "device release: the depth copy was refused");
    capture::finish(first, true);
    auto ui = capture::record_local_texture(native(gpu.list.Get()), color.input);
    require(bool(ui), "device release: the UI snapshot was refused");
    capture::finish_diagnostic_texture(ui, true);
    gpu.submit(); gpu.wait(); gpu.reset();
    capture::packet packet;
    capture::diagnostic_texture pixels;
    require(capture::acquire(native(gpu.foreign_queue.Get()), 7000, packet) && packet.pixel_ready && packet.capture_id == first &&
        capture::acquire_local_texture(ui, native(gpu.queue.Get()), pixels) == capture::status::ready,
      "device release: a snapshot was unavailable");
    auto *const depth_storage = reinterpret_cast<ID3D12Resource *>(packet.texture);
    auto *const ui_storage = reinterpret_cast<ID3D12Resource *>(pixels.texture);
    depth_storage->AddRef(); ui_storage->AddRef();
    const auto second = nominate(2);
    require(second && diagnostic.result == capture::status::recorded, "device release: the second depth copy was refused");
    capture::finish(second, true);
    {
      gate delayed(gpu.device.Get(), gpu.queue.Get());
      gpu.submit();
      auto release = std::async(std::launch::async, [&] {
        char line[320]{};
        const bool released = capture::release_device(native(gpu.device.Get()), line, sizeof(line));
        return std::make_pair(released, std::string(line));
      });
      require(release.wait_for(std::chrono::milliseconds(300)) == std::future_status::timeout,
        "release_device released a device whose queue still had its copy in flight");
      delayed.open();
      const auto [released, line] = release.get();
      std::printf("MEASURE device release: %s\n", line.c_str());
      require(released && line.rfind("Sunshine capture: released device", 0) == 0 &&
          line.find("snapshots=0") == std::string::npos && line.find("sources=0") == std::string::npos &&
          line.find("storage=0") == std::string::npos,
        "release_device kept or released nothing of a device whose GPU work finished");
    }
    gpu.wait();
    require(depth_storage->Release() == 0 && ui_storage->Release() == 0,
      "a released device's snapshot storage stayed referenced while a packet or ticket held it");
    require(references(plain.Get()) == 1 && references(depth.source.Get()) == 1 && references(color.source.Get()) == 1,
      "a released device's sources kept their resources while an adapter held them");
    require(references(gpu.queue.Get()) == queue_references - 1 && references(gpu.foreign_queue.Get()) == foreign_references - 1,
      "a released device's queue places kept their queues");
    require(!sunshine_native_identity::device_cookie(gpu.device.Get()), "a released device kept its identity");
    // What a holder keeps is refused, never read.
    gpu.reset();
    capture::observe_queue(native(gpu.queue.Get()));
    require(!nominate(3) && diagnostic.stage == capture::record_stage::missing_source, "a released source was recorded");
    capture::consumer_diagnostic consumed;
    auto target = destination(gpu.device.Get(), DXGI_FORMAT_R32_FLOAT);
    require(!capture::copy_current(native(consumer.list.Get()), packet, native(target.Get()),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &consumed) && consumed.result == capture::consumer_status::missing_input,
      "a released snapshot was read through its packet");
    require(capture::acquire_local_texture(ui, native(gpu.queue.Get()), pixels) != capture::status::ready,
      "a released snapshot was read through its ticket");
    {
      auto again = capture::retain_source(native(plain.Get()));
      require(again && again != held && references(plain.Get()) == 2, "a released source was retained again");
    }
    packet = {}; pixels = {}; ui = {}; held = {};

    // GPU work unfinished within the bound is kept for good: its sources and
    // queue places stay referenced.
    texture_case stuck_depth(gpu, DXGI_FORMAT_R32_FLOAT, 4);
    gpu.submit(); gpu.wait(); gpu.reset();
    input = stuck_depth.input;
    input.provider = sunshine_scene_depth::provider_kind::ngx;
    input.epoch = 195; input.source_id = 197; input.viewport = 0;
    input.valid_until = sunshine_scene_depth::lifetime::until_evaluation; input.force_snapshot = false;
    input.source_present_generation = capture::source_present_generation(input.source);
    input.native_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.proof = sunshine_scene_depth::state_proof::sdk_contract;
    const auto third = nominate(1);
    require(third && diagnostic.result == capture::status::recorded, "device release: the unfinished copy was refused");
    capture::finish(third, true);
    const auto stuck_references = references(stuck_depth.source.Get()), place_references = references(gpu.queue.Get());
    {
      gate stuck(gpu.device.Get(), gpu.queue.Get());
      gpu.submit();
      capture::testing::set_release_wait(50);
      char line[320]{};
      const bool released = capture::release_device(native(gpu.device.Get()), line, sizeof(line));
      capture::testing::set_release_wait(0);
      std::printf("MEASURE device release: %s\n", line);
      require(!released && std::strstr(line, "Sunshine capture: kept device") &&
          references(stuck_depth.source.Get()) == stuck_references && references(gpu.queue.Get()) == place_references,
        "release_device released objects of a device whose GPU work had not finished");
      stuck.open();
    }
    gpu.wait();
    gpu.check_debug_errors();
    std::printf("PASS device release: a source holds no device reference; a device's capture objects are released after "
      "its queues' GPU work, whoever holds them, and refused after; unfinished GPU work keeps them for good%s\n",
      gpu.debug_messages ? "; D3D12 validation clean" : "; D3D12 debug layer unavailable");
  }
}
// The API contract matrix's device layer (test_game3d_api_contract_device.cpp)
// includes this file for its fixture.
#ifndef SUNSHINE_DIAGNOSTIC_TEXTURE_FIXTURE_ONLY
int main(int argc, char **argv) {
  try {
    auto &clock = sunshine_game3d_fixture::fixture_clock();
    sunshine_game3d_fixture::take_wall_clock_option(argc, argv);
    require(clock.bind(GetModuleHandleW(nullptr)), "the probe view's test clock exports are missing");
    clock.engage();
    if (argc > 1 && std::strcmp(argv[1], "--gpu-validation") == 0) {
      // GPU-based validation checks each copy's layouts at execution time. It
      // needs the D3D12 debug layer (Windows Graphics Tools).
      ComPtr<ID3D12Debug> available;
      if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&available)))) {
        std::puts("SKIP GPU-based validation: the D3D12 debug layer (d3d12SDKLayers.dll) is not installed");
        return 77;
      }
      available.Reset();
      fixture gpu(true);
      enhanced_barrier_capture(gpu);
      // The latch's copies, and its refusals where an unexecuted earlier
      // list makes the proof stale, with each layout checked at execution.
      enhanced_layout_latch(gpu);
      std::puts("PASS diagnostic texture capture under GPU-based validation (enhanced layouts and the enhanced-layout latch)");
      return 0;
    }
    require(capture::testing::diagnostic_snapshot_regression(), "diagnostic retirement/fence/format policy regression");
    fixture gpu(false, started_off);
    unlocked_allocation(gpu);
    local_view_lease(gpu);
    first_recording_depth_capture(gpu);
    proven_state_end_of_frame(gpu);
    depth_unwanted(gpu);
    ngx_contract_depth_capture(gpu);
    copy_out_replay(gpu, DXGI_FORMAT_R32_FLOAT, 77, 12000);
    copy_out_replay(gpu, DXGI_FORMAT_R32G8X24_TYPELESS, 88, 12010);
    copy_out_lost_race(gpu);
    copy_out_reader_moves(gpu);
    cached_storage_per_shape(gpu);
    nomination_in_progress(gpu);
    ngx_nomination_in_progress(gpu);
    {
      // More reported queues than a game submits copies on (Assassin's
      // Creed Shadows): DLSS-G's compute queue still takes a place.
      queue_crowd crowd(gpu);
      compute_list_capture(gpu);
      dlssg_compute_list_capture(gpu);
    }
    queue_churn(gpu);
    depth_format_and_mips(gpu);
    local_same_queue_ordered_capture(gpu);
    immediate_consumer_without_list_hooks(gpu);
    moved_table_clear_boundary(gpu);
    list_lifecycle_coverage(gpu);
    enhanced_barrier_capture(gpu);
    enhanced_layout_latch(gpu);
    for (const bool shared : {false, true}) {
      observed_recording_color_capture(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, shared);
      observed_recording_color_capture(gpu, DXGI_FORMAT_R10G10B10A2_UNORM, shared);
      // Exact Hogwarts tag53 conflict: format24, flags5, declared UAV8 / observed192.
      observed_recording_color_capture(gpu, DXGI_FORMAT_R10G10B10A2_UNORM, shared,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      // HUDLess tag2 has the same state-proof contract as UI tags. Mask semantics
      // and absent application RT/UAV flags must not change that contract either.
      observed_recording_color_capture(gpu, DXGI_FORMAT_R10G10B10A2_UNORM, shared,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        DXGI_FORMAT_R10G10B10A2_UNORM,
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
        false, D3D12_RESOURCE_STATE_COPY_DEST);
      observed_recording_color_capture(gpu, DXGI_FORMAT_R8_UNORM, shared,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_NONE, false, D3D12_RESOURCE_STATE_COPY_DEST);
      observed_recording_color_capture(gpu, DXGI_FORMAT_B8G8R8A8_TYPELESS, shared,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        DXGI_FORMAT_B8G8R8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, false);
      declared_recording_color_capture(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, shared);
      declared_recording_color_capture(gpu, DXGI_FORMAT_R10G10B10A2_UNORM, shared);
      declared_recording_color_capture(gpu, DXGI_FORMAT_B8G8R8A8_TYPELESS, shared, DXGI_FORMAT_B8G8R8A8_UNORM,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, false);
    }
    retired_storage_reuse(gpu);
    captured_mutation(gpu, DXGI_FORMAT_R8_UNORM, 1);
    captured_mutation(gpu, DXGI_FORMAT_R8_UINT, 1);
    captured_mutation(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    captured_mutation(gpu, DXGI_FORMAT_R8G8B8A8_TYPELESS, 4, DXGI_FORMAT_R8G8B8A8_UNORM);
    captured_mutation(gpu, DXGI_FORMAT_B8G8R8A8_TYPELESS, 4, DXGI_FORMAT_B8G8R8A8_UNORM);
    captured_mutation(gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, 8);
    // C11: typeless UI allocations resolve to a typed snapshot, byte for
    // byte: R10G10B10A2 and B8G8R8X8 by their same-bits UNORM view, the
    // others only through a declared view of their family; A8_UNORM as is.
    captured_mutation(gpu, DXGI_FORMAT_R10G10B10A2_TYPELESS, 4, DXGI_FORMAT_R10G10B10A2_UNORM);
    captured_mutation(gpu, DXGI_FORMAT_B8G8R8X8_TYPELESS, 4, DXGI_FORMAT_B8G8R8X8_UNORM);
    captured_mutation(gpu, DXGI_FORMAT_R16G16B16A16_TYPELESS, 8, DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_R16G16B16A16_UNORM);
    captured_mutation(gpu, DXGI_FORMAT_R8_TYPELESS, 1, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM);
    local_a8_snapshot(gpu);
    for (const auto [format, declared] : {std::pair{DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_UNKNOWN},
           std::pair{DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM},
           std::pair{DXGI_FORMAT_R8_TYPELESS, DXGI_FORMAT_UNKNOWN}, std::pair{DXGI_FORMAT_A8_UNORM, DXGI_FORMAT_UNKNOWN}}) {
      texture_case image(gpu, format, format == DXGI_FORMAT_R16G16B16A16_TYPELESS ? 8 : 1);
      image.input.resource.native_format = declared;
      capture::record_diagnostic diagnostic;
      require(!capture::record_diagnostic_texture(native(gpu.list.Get()), image.input, &diagnostic) &&
          diagnostic.result == capture::status::unsupported_resource && diagnostic.stage == capture::record_stage::resource_region,
        "a typeless allocation without a declared view of its family, or a shared A8_UNORM copy, was recorded");
      gpu.submit(); gpu.wait(); gpu.reset();
    }
    std::puts("PASS typeless UI snapshots: R10G10B10A2 and B8G8R8X8 stored as UNORM, declared R16G16B16A16 and R8 views "
      "stored as declared, A8_UNORM live only; undeclared or foreign declarations and shared A8_UNORM refused");
    live_auxiliary_copy(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    live_auxiliary_copy(gpu, DXGI_FORMAT_R10G10B10A2_UNORM, 4);
    live_auxiliary_copy(gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, 8);
    live_auxiliary_copy(gpu, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 4, DXGI_FORMAT_R8G8B8A8_UNORM);
    live_auxiliary_copy(gpu, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 4, DXGI_FORMAT_B8G8R8A8_UNORM);
    live_auxiliary_copy(gpu, DXGI_FORMAT_R8G8B8A8_TYPELESS, 4, DXGI_FORMAT_R8G8B8A8_UNORM, true);
    live_auxiliary_copy(gpu, DXGI_FORMAT_B8G8R8A8_TYPELESS, 4, DXGI_FORMAT_B8G8R8A8_UNORM, true);
    for (const auto lifetime : {sunshine_scene_depth::lifetime::until_present, sunshine_scene_depth::lifetime::until_evaluation})
      for (const bool local : {false, true}) {
        live_auxiliary_copy(gpu, DXGI_FORMAT_B8G8R8A8_TYPELESS, 4, DXGI_FORMAT_B8G8R8A8_UNORM, local, lifetime);
        std::printf("PASS auxiliary lifetime=%u %s: strict-state admission/rejection, generation guard and exact BGRA bytes\n",
          unsigned(lifetime), local ? "local" : "shared");
      }
    auxiliary_consumer_replay_and_discard(gpu);
    replay_and_cancel(gpu);
    copy_out_takes_retired_fg_storage(gpu);
    // After the cases above: its Presents move the capture owner's Present
    // count.
    acquire_presenting_floor(gpu);
    // Last: it releases the fixture device's capture state.
    device_release(gpu);
    clock.report("diagnostic texture");
    std::puts("PASS diagnostic texture capture functional GPU regression (no performance measurement)");
    return 0;
  } catch (const std::exception &error) { std::fprintf(stderr, "FAIL: %s\n", error.what()); return 1; }
}
#endif
