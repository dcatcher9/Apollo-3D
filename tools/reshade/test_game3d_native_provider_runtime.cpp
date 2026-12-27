// SPDX-License-Identifier: GPL-3.0-only
// Provider metadata + real GPU UAV production -> native capture/calibration.
// The optional FG SDK exposes only ordinary SL metadata calls. It performs no
// capture and injects no depth binding, readiness, sampler result or fence.
#define SUNSHINE_DIRECT_RUNTIME_FIXTURE_ONLY
#include "test_streamline_direct_runtime.cpp"
#include "depth_refusal.h"
#include "game3d_controls.h"
#include "game3d_frame_record.h"
#include "game3d_ui_detection_contract.h"
#include "game3d_ui_layer.h"
#include "test_game3d_continuity.h"
#include "test_queue_order_script.h"
#include "test_sl_fixture_sdk.h"
#include "test_fixture_files.h"
#include "capture_lock_stats.h"
#include "../../src/game3d_debug_protocol.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
  // SUNSHINE_GAME3D_TEST_DIAGNOSTICS_OFF: the run keeps the Diagnostics switch
  // off. Either way candidates are bound directly (leased snapshots, live
  // layer copies) outside dumps: the switch only adds per-pass GPU timing.
  bool diagnostics_off() {
    const char *value = std::getenv("SUNSHINE_GAME3D_TEST_DIAGNOSTICS_OFF");
    return value && *value && std::strcmp(value, "0") != 0;
  }

  // The live layer as the add-on's execute handler left it, read inside
  // ReShade's execute event of the one list armed here (list: that native
  // list only; 0: the first executed): ReShade invokes callbacks in
  // registration order, so the test add-on's own handler ran and the native
  // ExecuteCommandLists has not yet (layer queue order).
  struct execute_probe_t {
    BOOL (*query)(sunshine_game3d::ui_layer::test_live_state *){};
    sunshine_game3d::ui_layer::test_live_state seen{};
    std::uint64_t list{};
    bool armed{}, probed{};
  } execute_probe;
  void probe_execute(api::command_queue *, api::command_list *commands) {
    if (!execute_probe.armed || execute_probe.probed) return;
    if (execute_probe.list && (!commands || commands->get_native() != execute_probe.list)) return;
    execute_probe.probed = execute_probe.query && execute_probe.query(&execute_probe.seen);
  }

  // The frame record of every Present (docs/reshade-sbs.md, Frame record),
  // copied in ReShade's reshade_present event, after the add-on wrote it in
  // that Present's present event; one entry per depth Present.
  struct record_history_t {
    BOOL (*query)(api::effect_runtime *, sunshine_game3d::frame_record *){};
    // Generic's hold as the Present left it (SunshineDepthTestGenericHold):
    // whether a Generic Present showed the copy it made (judge::present's
    // generic_own).
    BOOL (*generic_hold)(api::effect_runtime *, sunshine_game3d::test::generic_hold *){};
    std::vector<sunshine_game3d::frame_record> records;
  } record_history;
  // The continuity invariant (test_game3d_continuity.h): the supply of the
  // frame being recorded, which the frame's own Present takes, and the judge
  // every Present's record feeds. A Present made while generated is set (one
  // the game makes inside a later frame's recording) presents an earlier
  // frame, whose depth it holds, and leaves the supply to the recorded
  // frame's Present.
  // between: the generated Present follows its frame's real Present, before
  // the next frame's first call (judge::present). drops_permitted: every
  // Present's frame may drop its hold (a run's isolation retires its
  // viewport).
  struct continuity_log_t {
    game3d_continuity::supply pending;
    bool generated{}, between{}, drops_permitted{};
    const char *where{"session"};
    game3d_continuity::judge judge;
  } continuity_log;
  // The fixture's own queue calls on the game's queues and fences, and each
  // Present on the presenting queue (script_presenting): the unordered_read
  // judge's script (test_queue_order_script.h). An Execute names the
  // queue-order position the add-on gave it (its copy-out's when it made
  // one), read through the test add-on right after the call returned.
  queue_order_script::log script_order;
  const void *script_presenting{};
  BOOL (*script_last_execute)(std::uint64_t *, std::uint64_t *, BOOL *){};
  void script_execute(const void *queue) {
    std::uint64_t order_queue{}, order_ticket{};
    BOOL quiet{};
    if (!script_last_execute || !script_last_execute(&order_queue, &order_ticket, &quiet)) order_queue = order_ticket = 0;
    script_order.execute(queue, order_queue, order_ticket);
  }
  // Every Present the effect runtimes saw (the whole run's capture lock line).
  unsigned run_presents{};
  void record_present(api::effect_runtime *runtime) {
    ++run_presents;
    game3d_continuity::supply frame;
    if (!continuity_log.generated) {
      frame = continuity_log.pending; continuity_log.pending = {};
    }
    frame.drop_permitted = frame.drop_permitted || continuity_log.drops_permitted;
    sunshine_game3d::frame_record value;
    if (record_history.query && record_history.query(runtime, &value) && value.present &&
        (record_history.records.empty() || record_history.records.back().present != value.present)) {
      record_history.records.push_back(value);
      sunshine_game3d::test::generic_hold hold{};
      const bool generic_own = !continuity_log.generated && value.depth_owner == sunshine_game3d::source_slot::generic &&
        record_history.generic_hold && record_history.generic_hold(runtime, &hold) && hold.capture_ready && !hold.held;
      continuity_log.judge.present(value, frame, continuity_log.where, continuity_log.generated, continuity_log.between, generic_own);
      const bool ordered = value.depth_read_order == sunshine_game3d::read_order::ordered;
      script_order.present(script_presenting, value.present, ordered, value.depth_read_queue, value.depth_read_ticket);
    } else continuity_log.judge.unrecorded();
    // Every Present's line of the open per-Present trace (the fixture's, or a
    // session timeline's): this event sees the generated Presents too.
    native_trace.present(runtime);
  }

  // A display texture's last Release, seen through an interface the D3D12
  // runtime releases with the texture (SetPrivateDataInterface). Released
  // on the present thread it returns at once, and the run fails by that
  // thread; elsewhere it holds its thread until the gate opens.
  constexpr GUID release_sentinel_guid{0x5d0c1f7e, 0x93a2, 0x4b61, {0x8e, 0x4d, 0x27, 0xc9, 0x0b, 0x6a, 0xf3, 0x15}};
  struct release_sentinel final : IUnknown {
    std::atomic<ULONG> references{1};
    DWORD present_thread{GetCurrentThreadId()};
    std::atomic<DWORD> thread{};
    std::atomic<bool> released{}, finished{};
    HANDLE gate{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    // Set once the last Release began (released), before it waits for the gate.
    HANDLE entered{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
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
        thread = GetCurrentThreadId();
        released = true;
        SetEvent(entered);
        // A deadlock guard only: the run opens the gate within a second.
        if (thread != present_thread) WaitForSingleObject(gate, 30000);
        finished = true;
      }
      return left;
    }
  };
}

// The game's NGX SDK: the shared stand-in's exported entry points and
// parameter getters, hooked by production module discovery. The DLSS-G case
// creates feature 11 and sets only its named DLSSG.* inputs.
#include "test_ngx_stand_in.h"

namespace {
  // A fence's name in the unordered_read script, one per fence object: the
  // script is never cleared between frame scripts, and a fence created at a
  // released one's address (another ring's) is another fence, whose earlier
  // signals must not reach this one's waits. Small integers, never a heap
  // address.
  const void *script_fence_token() {
    static std::uintptr_t value = 0;
    return reinterpret_cast<const void *>(++value);
  }

  // A ring of recordings on a queue of the game's own: each entry is reset
  // (through ReShade, which names its native list) only when recorded into
  // again, once its last work completed, as Streamline's DLSS-G ring and a
  // game's own queues are. That Reset retires the recording's earlier copies;
  // the add-on reads their copy-outs on that queue earlier, once complete
  // (known gap C1 until 10-27).
  template<unsigned N> struct queue_ring {
    static constexpr unsigned size = N;
    com_ptr<ID3D12CommandQueue> queue;
    std::array<com_ptr<ID3D12CommandAllocator>, N> allocators;
    std::array<com_ptr<ID3D12GraphicsCommandList>, N> lists;
    std::array<std::uint64_t, N> values{};
    com_ptr<ID3D12Fence> done;
    const void *token{};  // done's name in the script (script_fence_token).
    std::uint64_t value{};
    unsigned at{};
    // The fence as the freshness rule's probes see it: they hold it weakly,
    // so no supply log keeps the game's device alive (release() ends it).
    std::shared_ptr<ID3D12Fence> watched;
    // Each entry's Resets, which retire its earlier recordings (retired()).
    std::shared_ptr<std::array<std::uint64_t, N>> resets = std::make_shared<std::array<std::uint64_t, N>>();

    void create(ID3D12Device *device, D3D12_COMMAND_LIST_TYPE type) {
      D3D12_COMMAND_QUEUE_DESC desc{}; desc.Type = type;
      checked(device->CreateCommandQueue(&desc, IID_PPV_ARGS(queue.put())), "Create a ring's queue");
      for (unsigned n = 0; n != N; ++n) {
        checked(device->CreateCommandAllocator(type, IID_PPV_ARGS(allocators[n].put())), "Create a ring's allocator");
        const auto direct = game_native_command;
        checked(device->CreateCommandList(0, type, allocators[n].p, nullptr, IID_PPV_ARGS(lists[n].put())),
          "Create a ring's list");
        game_native_command = direct;
        checked(lists[n]->Close(), "Close a ring's initial recording");
      }
      checked(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(done.put())), "Create a ring's fence");
      token = script_fence_token();
      done->AddRef();
      watched.reset(done.p, [](ID3D12Fence *fence) { fence->Release(); });
    }
    // Whether the work executed last on the ring completed; false once the
    // ring is released.
    std::function<bool()> completion() const {
      return [fence = std::weak_ptr<ID3D12Fence>(watched), until = value] {
        const auto held = fence.lock();
        return held && held->GetCompletedValue() >= until;
      };
    }
    // Whether entry n's recording that executes now has retired: the entry
    // was reset (recorded into again) since.
    std::function<bool()> retired(unsigned n) const {
      return [counts = resets, n, at = (*resets)[n]] { return (*counts)[n] != at; };
    }
    // Entry n, reset once its last work completed: its native list, open.
    std::uint64_t reset(unsigned n) {
      ++(*resets)[n];
      checked(done->SetEventOnCompletion(values[n], nullptr), "Wait for a ring entry's work");
      const auto direct = game_native_command;
      checked(allocators[n]->Reset(), "Reset a ring entry's allocator");
      checked(lists[n]->Reset(allocators[n].p, nullptr), "Reset a ring entry's recording");
      const auto native = game_native_command; game_native_command = direct;
      require(native && native != direct, "A ring entry's Reset did not name its native list");
      return native;
    }
    // The next entry, reset and open: its index (native: its native list).
    unsigned open_next(std::uint64_t &native) {
      const auto n = at; at = (at + 1) % N;
      native = reset(n);
      return n;
    }
    // Closes entry n and executes it on the ring's queue; the presenting
    // queue, if given, waits for it.
    void execute(unsigned n, ID3D12CommandQueue *presenting = nullptr) {
      checked(lists[n]->Close(), "Close a ring entry's recording");
      ID3D12CommandList *submitted[]{lists[n].p};
      queue->ExecuteCommandLists(1, submitted);
      script_execute(queue.p);
      checked(queue->Signal(done.p, values[n] = ++value), "Signal a ring entry's work");
      script_order.signal(queue.p, token, value);
      if (presenting) {
        checked(presenting->Wait(done.p, value), "Order the presenting queue after a ring's queue");
        script_order.wait(presenting, token, value);
      }
    }
    // Retires every recording once its work completed, as a game does at
    // its end: no copy on the ring stays unreadable.
    void drain() {
      for (unsigned n = 0; n != N; ++n) { reset(n); checked(lists[n]->Close(), "Close a drained ring recording"); }
    }
    // Waits for the queue's last work, as a game ends its device.
    void finish() {
      if (!queue.p) return;
      checked(queue->Signal(done.p, ++value), "Signal a ring's last work");
      script_order.signal(queue.p, token, value);
      checked(done->SetEventOnCompletion(value, nullptr), "Wait for a ring's queue");
    }
    void release() {
      for (unsigned n = 0; n != N; ++n) { lists[n].reset(); allocators[n].reset(); }
      queue.reset(); done.reset(); watched.reset();
      values = {}; value = 0; at = 0;
    }
  };

  // MEASURE lines of the capture lock's counters over a window of
  // elapsed_ms (run_contention, or a whole run): per role the acquisitions,
  // the contended ones, the summed and largest wait, the waits of a
  // millisecond or more (and per second), and the median and 99th
  // percentile wait over every acquisition and over the contended ones (an
  // uncontended acquisition waits 0; bucket upper bounds in microseconds);
  // the present thread's holds; and the holder sites waiters found, as
  // offsets in the test add-on (map them with its symbols), the waits on
  // sites past the named ones as holder other.
  void report_capture_lock(const char *label, const sunshine_streamline::depth_capture::lock_stats::values &values,
      std::uint64_t elapsed_ms, unsigned presents, unsigned threads, std::uint64_t lists) {
    namespace stats = sunshine_streamline::depth_capture::lock_stats;
    const double seconds = elapsed_ms ? double(elapsed_ms) / 1000. : 1.;
    const auto contended = [](const stats::role_values &value) { auto only = value; only.locks = only.waits; return only; };
    const auto role = [&](const char *name, const stats::role_values &value) {
      std::printf("MEASURE capture lock %s %s: locks=%llu waits=%llu wait_ms=%.3f wait_pct=%.4f max_ms=%.3f waits_1ms=%llu "
        "waits_1ms_per_s=%.3f p50_us=%llu p99_us=%llu contended_p50_us=%llu contended_p99_us=%llu" "\n", label, name,
        static_cast<unsigned long long>(value.locks), static_cast<unsigned long long>(value.waits),
        double(value.wait_ns) / 1e6, double(value.wait_ns) / 1e7 / seconds, double(value.max_ns) / 1e6,
        static_cast<unsigned long long>(value.long_waits), double(value.long_waits) / seconds,
        static_cast<unsigned long long>(stats::quantile_us(value, .5)), static_cast<unsigned long long>(stats::quantile_us(value, .99)),
        static_cast<unsigned long long>(stats::quantile_us(contended(value), .5)),
        static_cast<unsigned long long>(stats::quantile_us(contended(value), .99)));
    };
    std::printf("MEASURE capture lock %s: window_ms=%llu presents=%u presents_per_s=%.1f recorder_threads=%u recorder_lists=%llu" "\n",
      label, static_cast<unsigned long long>(elapsed_ms), presents, double(presents) / seconds, threads,
      static_cast<unsigned long long>(lists));
    role("game", values.game);
    role("present", values.present);
    std::printf("MEASURE capture lock %s present_hold: holds=%llu hold_ms=%.3f p50_us=%llu p99_us=%llu max_ms=%.3f" "\n", label,
      static_cast<unsigned long long>(values.present_hold.locks), double(values.present_hold.wait_ns) / 1e6,
      static_cast<unsigned long long>(stats::quantile_us(values.present_hold, .5)),
      static_cast<unsigned long long>(stats::quantile_us(values.present_hold, .99)), double(values.present_hold.max_ns) / 1e6);
    auto holders = values.holders;
    std::sort(holders.begin(), holders.end(), [](const auto &a, const auto &b) { return a.wait_ns > b.wait_ns; });
    for (const auto &holder : holders) {
      if (!holder.waits) continue;
      if (!holder.site) {
        std::printf("MEASURE capture lock %s holder other waits=%llu wait_ms=%.3f" "\n", label,
          static_cast<unsigned long long>(holder.waits), double(holder.wait_ns) / 1e6);
        continue;
      }
      const auto address = stats::site_address(holder.site);
      std::printf("MEASURE capture lock %s holder %s rva=0x%llx waits=%llu wait_ms=%.3f" "\n", label,
        stats::site_present(holder.site) ? "present" : "game",
        static_cast<unsigned long long>(address && address >= values.module_base ? address - values.module_base : 0),
        static_cast<unsigned long long>(holder.waits), double(holder.wait_ns) / 1e6);
    }
  }

  struct native_provider_fixture : direct_fixture {
    // Isolation retires a viewport by setting constants on as many scratch
    // viewports as the Streamline probe keeps (streamline_camera_probe.cpp
    // slot_count): the session timelines and the runtime layer.
    static constexpr unsigned retired_viewports = 4;
    using automatic_t = BOOL (*)(api::effect_runtime *, unsigned *);
    using scale_t = BOOL (*)(api::effect_runtime *, unsigned *, unsigned *, float *);
    using refusal_t = BOOL (*)(api::effect_runtime *, sunshine_depth_refusal::record *);
    automatic_t query_automatic{};
    scale_t query_scale{};
    refusal_t query_refusal{};
    unsigned fx_renders{};
    std::ofstream evidence;
    sunshine_streamline::extent active_area;

    struct status {
      unsigned flags{}, basis{}, scale_state{};
      float scale{};
      sunshine_streamline::provider::source_status source;
      bool ready() const { return flags & 4u; }
    };

    void no_effects() {
      unsigned count{};
      observed.runtime->enumerate_techniques(nullptr, [&](api::effect_runtime *, api::effect_technique) { ++count; });
      require(!count && observed.renders == fx_renders && !observed.inject && observed.ready_uniforms.empty(),
        "Provider capture/calibration depended on an FX technique or injected effect state");
    }
    status inspect() {
      status result;
      require(query_automatic(observed.runtime, &result.flags) &&
        query_scale(observed.runtime, &result.basis, &result.scale_state, &result.scale) &&
        query_provider_status(observed.runtime, &result.source), "Native provider UI observation failed");
      require(result.flags & 1u, "Native Game 3D became disabled");
      return result;
    }
    void log_status(const char *label, const status &s) {
      std::printf("MEASURE native-provider %s ready=%u scale_basis=%u scale_state=%u K=%.9g selected=%u capture_ready=%u reused=%u depth=%ux%u allocation=%ux%u tagged=%u,%u,%u,%u capture=%llu sequence=%llu\n",
        label, unsigned(s.ready()), s.basis, s.scale_state, s.scale, unsigned(s.source.selected), unsigned(s.source.ready),
        unsigned(s.source.reused_depth), s.source.current.width, s.source.current.height,
        selected->width, selected->height, active_area.left, active_area.top, active_area.width, active_area.height,
        static_cast<unsigned long long>(s.source.current.capture), static_cast<unsigned long long>(s.source.current.sequence));
      evidence << label << " ready=" << s.ready() << " basis=" << s.basis << " scale_state=" << s.scale_state <<
        " K=" << s.scale << " capture_ready=" << s.source.ready << " reused=" << s.source.reused_depth <<
        " allocation=" << selected->width << 'x' << selected->height <<
        " tagged=" << active_area.left << ',' << active_area.top << ',' << active_area.width << ',' << active_area.height <<
        " capture=" << s.source.current.capture << " sequence=" << s.source.current.sequence << '\n';
    }
    bool active(const status &s) const {
      return s.ready() && s.basis == unsigned(sunshine_game3d::automatic_scale_basis::camera_matrix) &&
        s.scale_state == unsigned(sunshine_game3d::automatic_scale_state::active) && std::isfinite(s.scale) && s.scale > 0 &&
        s.source.selected && s.source.ready && s.source.provider == sunshine_scene_depth::provider_kind::streamline &&
        s.source.current.resource == native(*selected) && s.source.current.width == active_area.width &&
        s.source.current.height == active_area.height && s.source.current.capture && s.source.current.sequence;
    }
    status settle(const char *label) {
      const auto until = clock.now() + 15000;
      unsigned consecutive{};
      status s;
      do {
        present_frame(); s = inspect();
        consecutive = active(s) && !s.source.reused_depth ? consecutive + 1 : 0;
        if (consecutive >= 12) { log_status(label, s); return s; }
      } while (clock.now() < until);
      log_status(label, s);
      throw std::runtime_error("Native provider did not establish ready projection scale and the actual supplied depth source");
    }
    // A line of the isolated runtime's ReShade.log containing every part.
    // Add-on lines reach it through the asynchronous log writer, and bounded
    // lines are written at most every 5 s of game time, so keep presenting
    // the current scenario for at most wait_ms of game time while waiting.
    // Engaged, every frame boundary drains the log writer (its quiesce), so
    // each read sees every line the add-on logged up to the last Present.
    bool reshade_log_contains(std::initializer_list<const char *> parts, std::uint64_t wait_ms = 7000) {
      const auto until = clock.now() + wait_ms;
      do {
        std::ifstream file(runtime_directory / "ReShade.log", std::ios::binary);
        for (std::string line; std::getline(file, line);)
          if (std::all_of(parts.begin(), parts.end(), [&](const char *part) { return line.find(part) != std::string::npos; }))
            return true;
        present_frame();
      } while (clock.now() < until);
      return false;
    }
    // How many lines of the isolated runtime's ReShade.log contain every part
    // now (no wait: add-on lines may still be in the asynchronous writer).
    std::size_t reshade_log_count(std::initializer_list<const char *> parts) {
      std::size_t count{};
      std::ifstream file(runtime_directory / "ReShade.log", std::ios::binary);
      for (std::string line; std::getline(file, line);)
        if (std::all_of(parts.begin(), parts.end(), [&](const char *part) { return line.find(part) != std::string::npos; }))
          ++count;
      return count;
    }
    // Those lines themselves, oldest first (no wait).
    std::vector<std::string> reshade_log_lines(std::initializer_list<const char *> parts) {
      std::vector<std::string> lines;
      std::ifstream file(runtime_directory / "ReShade.log", std::ios::binary);
      for (std::string line; std::getline(file, line);)
        if (std::all_of(parts.begin(), parts.end(), [&](const char *part) { return line.find(part) != std::string::npos; }))
          lines.push_back(line);
      return lines;
    }
    // The number right after field in line, searched from the end of after
    // when given; zero when either is missing.
    static std::uint64_t number_after(const std::string &line, const char *field, const char *after = nullptr) {
      std::size_t from = 0;
      if (after) {
        from = line.find(after);
        if (from == std::string::npos) return 0;
        from += std::strlen(after);
      }
      const auto at = line.find(field, from);
      return at == std::string::npos ? 0 : std::strtoull(line.c_str() + at + std::strlen(field), nullptr, 10);
    }
    // Whether a line of the isolated runtime's ReShade.log containing
    // line_part has a number above minimum right after field, presenting the
    // current scenario for at most wait_ms of game time while waiting
    // (bounded lines; read as reshade_log_contains reads).
    bool reshade_log_number_above(const char *line_part, const char *field, std::uint64_t minimum,
        std::uint64_t wait_ms = 7000) {
      const auto until = clock.now() + wait_ms;
      do {
        std::ifstream file(runtime_directory / "ReShade.log", std::ios::binary);
        for (std::string line; std::getline(file, line);) {
          if (line.find(line_part) == std::string::npos) continue;
          const auto at = line.find(field);
          if (at != std::string::npos && std::strtoull(line.c_str() + at + std::strlen(field), nullptr, 10) > minimum)
            return true;
        }
        present_frame();
      } while (clock.now() < until);
      return false;
    }
    // The test add-on's newest depth refusal (SunshineDepthTestLastRefusal).
    sunshine_depth_refusal::record last_refusal() {
      sunshine_depth_refusal::record value;
      require(query_refusal(observed.runtime, &value), "Test add-on refusal query failed");
      return value;
    }
    // The newest refusal once one after serial is recorded, presenting the
    // current scenario for at most wait_ms. No log line is awaited.
    sunshine_depth_refusal::record refusal_after(std::uint64_t serial, std::uint64_t wait_ms = 2000) {
      const auto until = clock.now() + wait_ms;
      auto value = last_refusal();
      while (value.serial <= serial && clock.now() < until) {
        present_frame();
        value = last_refusal();
      }
      return value;
    }
    // The provider's status lines: an API source's ("Sunshine Streamline|NGX
    // depth: <status>; source_selected=...") and its fallback or handoff
    // ("Sunshine API depth:").
    std::vector<std::string> provider_lines() {
      std::vector<std::string> lines;
      std::ifstream file(runtime_directory / "ReShade.log", std::ios::binary);
      for (std::string line; std::getline(file, line);)
        if (line.find("source_selected=") != std::string::npos || line.find("Sunshine API depth: ") != std::string::npos)
          lines.push_back(line);
      return lines;
    }
    // Whether a Present's frame record states the selection one provider
    // status line logged: Generic or the handoff hold, else the API rung with
    // pixels (fresh or held as the line's display says) or H in mono.
    static bool record_logs(const sunshine_game3d::frame_record &r, const std::string &line) {
      using sunshine_game3d::source_slot;
      using sunshine_game3d::source_state;
      const auto has = [&](const char *part) { return line.find(part) != std::string::npos; };
      const auto &hold = r[source_slot::hold];
      if (has("Sunshine API depth: ")) {
        if (has("holding API ownership (mono)"))
          return r.depth_owner == source_slot::hold && hold.state == source_state::mono &&
            !std::strcmp(hold.reason, "source_handoff");
        return has("using generic depth fallback") && r.depth_owner == source_slot::generic &&
          hold.state == source_state::absent;
      }
      if (has("source_selected=1") && r.present != number_after(line, " present=")) return false;
      const auto api = has("Sunshine NGX depth: ") ? sunshine_game3d::source_api::ngx :
        sunshine_game3d::source_api::streamline;
      if (!has("final_ready=1"))
        return r.depth_owner == source_slot::hold && hold.state == source_state::mono && hold.key.api == api;
      if (r.depth_owner != source_slot::fg_depth && r.depth_owner != source_slot::scene_depth) return false;
      const auto &row = r[r.depth_owner];
      return row.state == (has("display=reused_depth") ? source_state::held : source_state::ready) && row.key.api == api;
    }
    // Every provider status line since the last check names the selection of
    // a Present's frame record, in order, each after the previous one's. The
    // record is written but read by nothing else (P0b); this is its runtime
    // contract with the log.
    std::size_t matched_lines{};
    std::uint64_t matched_present{};
    void require_records_match_log(const char *label) {
      // The asynchronous writer flushes this scenario's lines meanwhile (in
      // game time; an engaged clock drains the log at every frame boundary).
      for (const auto until = clock.now() + 300; clock.now() < until;) present_frame();
      const auto lines = provider_lines();
      auto &records = record_history.records;
      std::size_t next{}, matched{};
      for (; matched_lines < lines.size(); ++matched_lines, ++matched) {
        const auto &line = lines[matched_lines];
        auto at = next;
        while (at < records.size() && (records[at].present <= matched_present || !record_logs(records[at], line))) ++at;
        if (at == records.size()) {
          std::printf("MEASURE native-provider record-log %s unmatched after %zu records: %s\n", label, next, line.c_str());
          for (auto i = next; i < records.size() && i < next + 8; ++i) log_record("record-log-candidate", records[i]);
          throw std::runtime_error(std::string("A provider status line names no frame record's selection: ") + label);
        }
        next = at + 1; matched_present = records[at].present;
      }
      std::printf("MEASURE native-provider record-log %s lines=%zu records=%zu\n", label, matched, records.size());
      // A later line names a later Present than the last matched one. The
      // newest record stays for require_record.
      if (records.size() > 1)
        records.erase(records.begin(), records.begin() + std::ptrdiff_t(std::min(next, records.size() - 1)));
    }
    void log_record(const char *label, const sunshine_game3d::frame_record &r) {
      using sunshine_game3d::source_slot;
      std::printf("MEASURE native-provider record %s present=%llu owner=%s", label,
        static_cast<unsigned long long>(r.present), sunshine_game3d::name(r.depth_owner));
      for (const auto slot : {source_slot::fg_depth, source_slot::scene_depth, source_slot::hold, source_slot::generic,
          source_slot::backbuffer, source_slot::hudless}) {
        const auto &row = r[slot];
        std::printf(" %s={%s %s api=%s fallback=%s first_ready=%llu}", sunshine_game3d::name(slot),
          sunshine_game3d::name(row.state), row.reason, sunshine_game3d::name(row.key.api),
          sunshine_game3d::name(row.fallback_to), static_cast<unsigned long long>(row.first_ready_ms));
      }
      std::printf("\n");
    }
    const sunshine_game3d::frame_record &newest_record() {
      require(!record_history.records.empty(), "No frame record was written for a Present");
      return record_history.records.back();
    }
    // The newest Present's depth owner, and one row's state and reason.
    void require_record(const char *label, sunshine_game3d::source_slot owner, sunshine_game3d::source_slot slot,
        sunshine_game3d::source_state state, const char *reason = nullptr) {
      const auto &r = newest_record();
      const auto &row = r[slot];
      if (r.depth_owner == owner && row.state == state && (!reason || !std::strcmp(row.reason, reason))) return;
      log_record(label, r);
      throw std::runtime_error(std::string("The frame record does not state the provider's selection: ") + label);
    }
    static bool same_scale(float a, float b) {
      return std::isfinite(a) && std::isfinite(b) && std::abs(a-b) <= std::max(1.f,std::abs(b))*1e-5f;
    }
    // The production Dump3D mailbox (src/game3d_debug_protocol.h) with this
    // process as its consumer, nonce naming the scenario: request() asks the
    // loaded add-on for one dump while the scenario keeps presenting and
    // returns its metadata. The response stays valid until release(), the
    // next request or the mailbox's end. (The UI hook scenarios below keep
    // their own copies of this protocol, unchanged so that those scenarios
    // stay as they were validated.)
    struct dump_mailbox {
      native_provider_fixture &fixture;
      HANDLE handle{};
      game3d_debug::shared_state_t *state{};
      std::uint64_t request_id{};
      dump_mailbox(native_provider_fixture &owner, std::uint64_t nonce) : fixture(owner) {
        namespace dump = ::game3d_debug;
        const auto name = std::wstring(dump::mapping_prefix) + std::to_wstring(GetCurrentProcessId());
        handle = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
        require(handle != nullptr, "Loaded add-on did not publish its production Dump3D mailbox");
        state = static_cast<dump::shared_state_t *>(MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(dump::shared_state_t)));
        require(state && state->signature == dump::magic && state->protocol_version == dump::version,
          "Production Dump3D mailbox is incompatible");
        FILETIME created{}, exited{}, kernel{}, user{};
        require(GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user), "Identify the Dump3D consumer");
        state->consumer_pid = GetCurrentProcessId();
        state->consumer_creation_time = (std::uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
        state->consumer_nonce = nonce;
      }
      dump_mailbox(const dump_mailbox &) = delete;
      dump_mailbox &operator=(const dump_mailbox &) = delete;
      ~dump_mailbox() {
        if (state) { release(); UnmapViewOfFile(state); }
        if (handle) CloseHandle(handle);
      }
      void release() {
        if (request_id) InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&state->released_id), request_id);
      }
      nlohmann::json request(const char *incomplete) {
        namespace dump = ::game3d_debug;
        request_id = state->request_id + 1;
        InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&state->request_id), request_id);
        const auto until = fixture.clock.wall_now() + 10000;
        while (std::uint64_t(InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&state->response_id), 0, 0)) != request_id &&
            fixture.clock.wall_now() < until)
          fixture.present_frame();
        require(state->response_id == request_id && state->response.result == dump::status::complete &&
            state->response.json_bytes <= dump::max_json_bytes && state->response.texture_count <= dump::max_textures, incomplete);
        return nlohmann::json::parse(std::string(state->json, state->response.json_bytes));
      }
    };

    // One case as a frame script (README, native provider fixture): warm_up
    // presents until the case's starting state holds, stimulus presents the
    // frames under test and judges them, and recovery restores the fixture's
    // control. Every frame of a script begins before its deadline, the sum of
    // the bounds its own waits allow, so a case that stops making progress
    // fails by name; MEASURE reports each case's time. Both are wall time:
    // its waits are bounded in game time (clock.now()), which an engaged
    // clock plays faster than real time, and its hitches move game time at
    // once (clock.hitch()).
    struct frame_script {
      const char *name;
      std::uint64_t deadline_ms;
      std::function<void()> warm_up, stimulus, recovery;
    };
    const char *script_name{};
    std::uint64_t script_deadline{};
    // One game frame and its Present, observed without FX. The deadline is
    // wall time (a bound on a case that stops making progress).
    void present_frame() {
      if (script_deadline && clock.wall_now() >= script_deadline)
        throw std::runtime_error(std::string("Native provider case ") + script_name + " passed its frame deadline");
      step(); no_effects();
    }
    void run_script(const frame_script &script) {
      // Frames outside any script are judged as the session's.
      end_segment("session");
      const auto started = clock.wall_now();
      script_name = script.name; script_deadline = started + script.deadline_ms;
      continuity_log.where = script.name;
      struct end_script {
        native_provider_fixture &fixture;
        ~end_script() { fixture.script_name = nullptr; fixture.script_deadline = 0; continuity_log.where = "session"; }
      } scope{*this};
      if (script.warm_up) script.warm_up();
      script.stimulus();
      if (script.recovery) script.recovery();
      std::printf("MEASURE native-provider case=%s elapsed_ms=%llu deadline_ms=%llu\n", script.name,
        static_cast<unsigned long long>(clock.wall_now() - started), static_cast<unsigned long long>(script.deadline_ms));
      script_violations = continuity_log.judge.take();
      require_ordered_reads(script.name);
      if (continuity_per_script) require_continuity(script.name, script_violations);
      end_segment(script.name);
    }

    // The continuity invariant's supply log (test_game3d_continuity.h): each
    // frame function names the legal sources it supplies at the call that
    // supplies them, as this fixture knows them (never as the add-on reports
    // them). A frame that names none supplies none. The runtime layer judges
    // each case's violations itself (continuity_per_script false).
    bool continuity_per_script{true};
    std::vector<game3d_continuity::violation> script_violations;
    static void supplied(std::uint8_t sources, game3d_continuity::limitation meets = game3d_continuity::limitation::none) {
      continuity_log.pending.add(sources, sunshine_game3d_fixture::fixture_clock().now(), meets);
    }
    // A source the add-on may show but need not: an EITHER outcome, or the
    // full-size decoy view every game frame draws (a Generic end-of-frame
    // capture that API ownership leaves aside, H).
    static void permitted_supply(std::uint8_t sources) {
      continuity_log.pending.allow(sources, sunshine_game3d_fixture::fixture_clock().now());
    }
    // A later call of the same frame withdrew what it supplied.
    static void withdraw_supply() { continuity_log.pending = {}; }
    // The copy-out contract (docs/reshade-sbs.md, Copy-out on the producer
    // queue) as the freshness rule reads a legal copy recorded on a queue
    // other than the presenting one: the add-on copies every such copy out on
    // its own queue (a source's first copies too since U-C1b, 10-27), and the
    // presenting queue reads that copy-out once its work completed (or once
    // the game's own fence waits order it after it, U-C1, which the rule
    // does not count: it never asks for a read earlier than certain).
    static void supplied_elsewhere(std::uint8_t sources) {
      continuity_log.pending.add_elsewhere(sources, sunshine_game3d_fixture::fixture_clock().now());
    }
    static void completes(std::uint8_t sources, std::function<bool()> probe) {
      continuity_log.pending.completes(sources, std::move(probe));
    }
    // unordered_read (README, Session-level tests): every read the add-on
    // recorded as ordered by the queue-order model, and every read the script
    // knows was still in flight, must be ordered after its producer by the
    // script's own Execute, Signal and Wait calls (test_queue_order_script.h).
    // No known gap excuses one: the add-on showed depth its copy had not
    // written yet.
    unsigned ordered_reads{};
    void require_ordered_reads(const char *label) {
      ordered_reads += unsigned(script_order.reads.size());
      const auto failures = script_order.unordered_reads();
      if (failures.empty()) return;
      for (std::size_t i = 0; i != failures.size() && i != 8; ++i)
        std::printf("MEASURE native-provider unordered_read %s %s\n", label, failures[i].c_str());
      throw std::runtime_error(std::string("unordered_read: a Present read a copy its producer's fences do not order it after: ") + label);
    }
    // Every violation must be a known gap's (each row's count is reported);
    // any other fails the run with its record.
    void require_continuity(const char *label, const std::vector<game3d_continuity::violation> &violations) {
      std::array<unsigned, game3d_continuity::gap_count> known{};
      std::size_t unknown{};
      for (const auto &value : violations) {
        const auto row = game3d_continuity::excused(value);
        if (row >= 0) { ++known[std::size_t(row)]; continue; }
        if (++unknown <= 8) std::printf("MEASURE native-provider continuity-violation %s\n", game3d_continuity::describe(value).c_str());
      }
      if (violations.empty() && !std::strcmp(label, "session")) return;
      std::printf("MEASURE native-provider continuity %s violations=%zu unknown=%zu", label, violations.size(), unknown);
      for (std::size_t i = 0; i != known.size(); ++i)
        if (known[i]) std::printf(" %s=%u", game3d_continuity::known_gaps[i].id, known[i]);
      std::printf("\n");
      if (unknown)
        throw std::runtime_error(std::string("A Present lost depth while a legal source supplied it, or held depth past its source age: ") +
          label + " (" + game3d_continuity::describe(violations.front()) + ")");
    }
    // The run's tallies over its segments.
    struct continuity_totals {
      std::array<game3d_continuity::row_tally, game3d_continuity::gap_count> rows{};
      unsigned presents{}, legal{}, shown{}, generic{}, unrecorded{}, stalls{};
    } continuity_session;
    // Ends a segment of the run, a frame script or the session's frames
    // between scripts (whose violations are judged here; a script's are
    // run_script's): with continuity_per_script, each known gap supplied in
    // the segment must have been violated in it (otherwise the gap closed and
    // its row must go). Its tallies join the run's and the judge restarts
    // (keeping the supply history), so no segment's arming or loss stands in
    // for another's.
    void end_segment(const char *label) {
      if (!std::strcmp(label, "session")) require_continuity(label, continuity_log.judge.take());
      const auto &judge = continuity_log.judge;
      for (std::size_t i = 0; i != game3d_continuity::gap_count; ++i) {
        const auto &row = judge.rows()[i];
        if (continuity_per_script && row.exercised && !row.violations)
          throw std::runtime_error(std::string("Continuity known gap ") + game3d_continuity::known_gaps[i].id +
            " was supplied in " + label + " without a violation: the gap closed, so remove its row");
        continuity_session.rows[i].exercised += row.exercised;
        continuity_session.rows[i].violations += row.violations;
      }
      continuity_session.presents += judge.presents(); continuity_session.legal += judge.legal_presents();
      continuity_session.shown += judge.shown(); continuity_session.generic += judge.shown_generic();
      continuity_session.unrecorded += judge.unrecorded_presents(); continuity_session.stalls += judge.stalls();
      continuity_log.judge.restart();
    }
    // At the end of a run: the violations outside any script, then the
    // run's tallies.
    void require_continuity_rows() {
      end_segment("session");
      const auto &total = continuity_session;
      std::printf("MEASURE native-provider continuity-session presents=%u legal=%u shown=%u generic=%u unrecorded=%u stalls=%u",
        total.presents, total.legal, total.shown, total.generic, total.unrecorded, total.stalls);
      for (std::size_t i = 0; i != game3d_continuity::gap_count; ++i)
        std::printf(" %s={supplied=%u violations=%u}", game3d_continuity::known_gaps[i].id, total.rows[i].exercised,
          total.rows[i].violations);
      std::printf("\nMEASURE native-provider continuity-found-defects %s\n", game3d_continuity::found_defects(total.rows).c_str());
    }

    void load_native(const fs::path &directory) {
      evidence.open(directory / "native-provider-status.txt"); evidence.precision(9);
      const auto until = clock.wall_now() + 30000;
      while ((!observed.runtime || !observed.reloads) && clock.wall_now() < until) step();
      require(observed.runtime && observed.reloads, "Provider fixture runtime initialization failed");
      check_unified_addon();
      const auto module = GetModuleHandleW(L"SunshineSBSTest.addon64");
      capture = reinterpret_cast<capture_t>(GetProcAddress(module, "SunshineStreamlineTestCapture"));
      query_provider_status = reinterpret_cast<provider_status_t>(GetProcAddress(module, "SunshineDepthTestProviderStatus"));
      query_automatic = reinterpret_cast<automatic_t>(GetProcAddress(module, "SunshineGame3DTestQueryAutomatic"));
      query_scale = reinterpret_cast<scale_t>(GetProcAddress(module, "SunshineGame3DTestQueryScale"));
      query_refusal = reinterpret_cast<refusal_t>(GetProcAddress(module, "SunshineDepthTestLastRefusal"));
      require(capture && query_provider_status && query_automatic && query_scale && query_refusal,
        "Test add-on lacks native provider metadata adapter, passive UI observations or the refusal query");
      record_history.query = reinterpret_cast<decltype(record_history.query)>(
        GetProcAddress(module, "SunshineGame3DTestFrameRecord"));
      require(record_history.query, "Test add-on lacks the frame record");
      record_history.generic_hold = reinterpret_cast<decltype(record_history.generic_hold)>(
        GetProcAddress(module, "SunshineDepthTestGenericHold"));
      require(record_history.generic_hold, "Test add-on lacks Generic's hold");
      script_last_execute = reinterpret_cast<decltype(script_last_execute)>(GetProcAddress(module, "SunshineQueueOrderTestLastExecute"));
      require(script_last_execute, "Test add-on lacks the queue-order position of an Execute");
      script_presenting = queue.p;
      script_order.enabled = true;
      // The Diagnostics switch on, as the panel sets it, unless
      // SUNSHINE_GAME3D_TEST_DIAGNOSTICS_OFF keeps it off: it adds per-pass
      // GPU timing only, so candidates stay bound directly either way.
      const auto set_diagnostics = reinterpret_cast<BOOL (*)(BOOL)>(GetProcAddress(module, "SunshineGame3DTestSetDiagnostics"));
      require(set_diagnostics && set_diagnostics(diagnostics_off() ? FALSE : TRUE),
        "Test add-on cannot set the Diagnostics switch");
      sunshine_test_files::rename_when_free(directory / "effects" / effect_file, directory / "effects" / "SunshineGame3D.fx.disabled");
      const auto reloads = observed.reloads;
      observed.runtime->reload_effect_next_frame(nullptr);
      const auto empty_until = clock.wall_now() + 30000;
      unsigned count = 1;
      do {
        step(); count = 0;
        observed.runtime->enumerate_techniques(nullptr, [&](api::effect_runtime *, api::effect_technique) { ++count; });
      } while ((observed.reloads == reloads || count) && clock.wall_now() < empty_until);
      require(observed.reloads > reloads && !count, "FX remained loaded before provider tests");
      for (const auto &entry : fs::recursive_directory_iterator(directory / "effects"))
        require(entry.path().extension() != ".fx", "Provider fixture still has an installed FX");
      fx_renders = observed.renders; no_effects();
      initialize_camera(); create_pipeline(); create_compute();
      // Expedition 33 allocates 2228x1256 at 4K, while its tagged scene uses
      // only 2228x1253. Keep that exact allocation for the SDK crop regression.
      first = target_uav(width == 3840 && height == 2160 ? 2228 : width/2,
        width == 3840 && height == 2160 ? 1256 : height/2, 0);
      selected = first.get();
      active_area = {0, 0, selected->width, selected->height};
      decoy = target(width, height, 1, 9);
      reshade::register_event<reshade::addon_event::reset_command_list>(observe_reset);
      // Every provider status line from here on must name a recorded Present.
      reshade::register_event<reshade::addon_event::reshade_present>(record_present);
      // What completed before a real Present's decision (judge::before_present).
      before_present = [] { if (!continuity_log.generated) continuity_log.judge.before_present(continuity_log.pending); };
      for (const auto until = clock.now() + 300; clock.now() < until;) { step(); no_effects(); }
      // The renderer is built off the Present; in an empty store its shaders
      // compile first (test_addon_unload_runtime.cpp): 3 s idle, over 15 s on
      // a busy machine.
      require(reshade_log_contains({"add-on GPU renderer ready"}, 60000), "The add-on's renderer never became ready");
      matched_lines = provider_lines().size();
    }

    // A frame of the direct fixture's SR evaluation through its capture
    // adapter, in the UAV state its recording names: a legal source while the
    // evaluation succeeds.
    void evaluated_frame() {
      draw_frame();
      permitted_supply(game3d_continuity::generic_boundary);
      if (capture && emit && valid_evaluation && mode == capture_mode::version_two) supplied(game3d_continuity::sr_evaluate);
    }

    void run_streamline() {
      continuity_log.where = "streamline";
      struct end_phase { ~end_phase() { continuity_log.where = "session"; } } phase;
      render_tracked_depth = [&] { evaluated_frame(); };
      const auto first_ready = settle("SL-UAV-over-native-DSV");
      require(ticket && v2_capture_calls, "Native provider fixture never nominated actual produced UAV depth");
      {
        using sunshine_game3d::source_slot;
        using sunshine_game3d::source_state;
        require_record("SL-UAV-over-native-DSV", source_slot::scene_depth, source_slot::scene_depth, source_state::ready,
          "fresh_copy");
        require_record("SL-UAV-over-native-DSV", source_slot::scene_depth, source_slot::fg_depth, source_state::inactive,
          "FG_off");
        require_record("SL-UAV-over-native-DSV", source_slot::scene_depth, source_slot::generic, source_state::inactive,
          "API_depth_owner");
        require(newest_record()[source_slot::scene_depth].key.api == sunshine_game3d::source_api::streamline &&
          newest_record()[source_slot::scene_depth].first_ready_ms, "The frame record named another scene depth source");
      }
      const auto before_reload = observed.reloads;
      observed.runtime->reload_effect_next_frame(nullptr);
      const auto reload_until = clock.now() + 15000;
      do {
        present_frame(); const auto s = inspect();
        require(active(s) && same_scale(s.scale, first_ready.scale), "FX reload reset native provider capture or scale");
      } while (observed.reloads == before_reload && clock.now() < reload_until);
      require(observed.reloads > before_reload, "Native provider empty-FX reload did not complete");
      const auto fresh = inspect();
      log_status("SL-after-FX-reload", fresh);
      require(active(fresh) && !fresh.source.reused_depth, "Native provider showed no fresh depth before the failed evaluations");
      const auto fresh_tick = clock.now();

      // Failed evaluations hold the newest completed copy within its source
      // age, like any failed or missing successor, then stay current-color
      // mono: never another copy, never a hold after mono, never Generic, and
      // the native scale is held throughout. (The fixture's window used to be
      // in the background here, where every Present invalidated reuse.)
      valid_evaluation = false;
      unsigned mono{}, holds{};
      for (const auto until = clock.now() + 15000; mono < 4 && clock.now() < until;) {
        // The hold is decided after this tick, within the capture's age,
        // and the capture is older than fresh_tick.
        const auto presented = clock.now();
        present_frame(); const auto s = inspect();
        require(s.source.selected && same_scale(s.scale, first_ready.scale),
          "Failed provider evaluation fell back to Generic or discarded native scale");
        if (s.source.ready) {
          const bool held = !mono && s.source.reused_depth && s.source.current.capture == fresh.source.current.capture &&
            s.source.current.sequence == fresh.source.current.sequence &&
            presented - fresh_tick < sunshine_freshness::source_age_ms;
          if (!held) {
            log_status("SL-failed-evaluation-unexpected-depth", s);
            std::printf("MEASURE native-provider SL-failed-evaluation holds=%u mono=%u fresh_capture=%llu fresh_sequence=%llu age_ms=%llu\n",
              holds, mono, static_cast<unsigned long long>(fresh.source.current.capture),
              static_cast<unsigned long long>(fresh.source.current.sequence),
              static_cast<unsigned long long>(presented - fresh_tick));
          }
          require(held, "Failed provider evaluation showed depth other than its newest completed copy, or after its age bound");
          require_record("SL-failed-evaluation-held", sunshine_game3d::source_slot::scene_depth,
            sunshine_game3d::source_slot::scene_depth, sunshine_game3d::source_state::held, "retained_copy");
          ++holds;
          continue;
        }
        ++mono;
        require(!s.ready() && !s.source.reused_depth &&
          s.scale_state == unsigned(sunshine_game3d::automatic_scale_state::held),
          "Failed provider evaluation reused stale depth after mono or did not hold the native scale");
        require_record("SL-failed-evaluation-mono", sunshine_game3d::source_slot::hold, sunshine_game3d::source_slot::hold,
          sunshine_game3d::source_state::mono, "provider_associated");
      }
      require(mono >= 4, "Failed provider evaluations kept showing depth past the held copy's age bound");
      std::printf("MEASURE native-provider SL-failed-evaluation holds=%u mono=%u\n", holds, mono);
      log_status("SL-failed-evaluation-held", inspect());
      valid_evaluation = true;
      const auto recovered = settle("SL-recovered");
      require(same_scale(recovered.scale, first_ready.scale), "Recovering the same provider source reset native scale");
      std::puts("PASS native SL provider: real lower-resolution UAV/copy/fences/sampling over full-resolution Generic decoy, matrix scale, FX reload, failed evaluation and recovery; no FX");
    }

    // Dynamic resolution retires display storage (ACS 10-27b: 316 render-size
    // changes; its release took 17 and 81 ms on the present thread). Two
    // larger shapes retire the first one's display: its texture's last
    // Release runs on another thread while Presents go on, and a runtime
    // teardown (ResizeBuffers) does not return before that release finished.
    std::vector<std::unique_ptr<uav_target>> resized_targets;
    void run_display_release() {
      const auto display = reinterpret_cast<bool (*)(api::effect_runtime *, std::uint64_t *)>(
        GetProcAddress(GetModuleHandleW(L"SunshineSBSTest.addon64"), "SunshineStreamlineTestDisplay"));
      std::uint64_t texture{};
      require(display && display(observed.runtime, &texture) && texture, "The test add-on names no active display texture");
      // Never freed: the D3D12 runtime holds it until the texture goes.
      auto *sentinel = new release_sentinel;
      checked(reinterpret_cast<ID3D12Resource *>(texture)->SetPrivateDataInterface(release_sentinel_guid, sentinel),
        "Attach the release sentinel to the display texture");
      sentinel->Release();
      const auto resize = [&](unsigned grow, const char *label) {
        resized_targets.push_back(target_uav(first->width + 64 * grow, first->height + 32 * grow, 0));
        selected = resized_targets.back().get();
        active_area = {0, 0, selected->width, selected->height};
        settle(label);
      };
      resize(1, "SL-display-grown");
      // The content sampler's reference to the first display ends with its
      // sample; the next shape retires that display.
      for (const auto until = clock.now() + 300; clock.now() < until;) present_frame();
      // From the third shape to the runtime reset the Presents hold game time
      // (hold_game_time): the sentinel holds the first display's release on
      // its pool thread across Presents on purpose, and an engaged frame
      // boundary's quiesce would wait for it. No game time passes meanwhile,
      // so the wait for the release is bounded in wall time.
      struct release_hold {
        bool &held;
        ~release_hold() { held = false; }
      } hold{hold_game_time};
      hold_game_time = true;
      // The add-on submits the release job at a Present (its pool family is
      // then out: SunshineGame3DTestQuiesce without a wait names it); after
      // that Present an engaged fixture waits for the job to reach the
      // sentinel, so the case ends at that same Present on any machine.
      // --wall-clock presents on until the release, as before the clock.
      const auto pool_out = reinterpret_cast<BOOL (*)(unsigned, unsigned *)>(
        GetProcAddress(GetModuleHandleW(L"SunshineSBSTest.addon64"), "SunshineGame3DTestQuiesce"));
      require(pool_out != nullptr, "The test add-on does not report its pool work");
      const auto release_out = [&] {
        unsigned out = 0;
        return !pool_out(0, &out) &&
          (out & sunshine_game3d::pool::family_bit(sunshine_game3d::pool::family::display_release)) != 0;
      };
      resized_targets.push_back(target_uav(first->width + 128, first->height + 64, 0));
      selected = resized_targets.back().get();
      active_area = {0, 0, selected->width, selected->height};
      for (const auto until = clock.wall_now() + 5000; !sentinel->released && clock.wall_now() < until;) {
        present_frame();
        if (clock.engaged() && release_out()) WaitForSingleObject(sentinel->entered, 2000);
      }
      require(sentinel->released, "A retired display texture was never released");
      require(sentinel->thread != sentinel->present_thread, "A retired display texture was released on the present thread");
      for (unsigned i = 0; i != 4; ++i) present_frame();
      require(!sentinel->finished, "Presents waited for a retired display's release");
      // ReShade's runtime reset destroys the add-on's runtime state
      // (destroy_effect_runtime), which waits for the release.
      std::thread opener([sentinel] { Sleep(300); SetEvent(sentinel->gate); });
      for (auto &backbuffer : backbuffers) backbuffer.reset();
      const auto resized = swapchain->ResizeBuffers(2, width, height, source_format, 0);
      const bool drained = sentinel->finished;
      opener.join();
      checked(resized, "Reset the runtime with ResizeBuffers");
      require(drained, "A runtime teardown returned before its display release finished");
      for (unsigned i = 0; i != 2; ++i) checked(swapchain->GetBuffer(i, IID_PPV_ARGS(backbuffers[i].put())), "Get the reset backbuffer");
      hold_game_time = false;
      // The reset runtime shows depth again from a later copy: until then the
      // fixture's SR depth is permitted, not owed.
      selected = first.get();
      active_area = {0, 0, selected->width, selected->height};
      render_tracked_depth = [&] { draw_frame(); permitted_supply(game3d_continuity::generic_boundary | game3d_continuity::sr_evaluate); };
      for (const auto until = clock.now() + 15000; clock.now() < until;) {
        present_frame();
        if (const auto s = inspect(); active(s) && !s.source.reused_depth) break;
      }
      render_tracked_depth = [&] { evaluated_frame(); };
      settle("SL-after-runtime-reset");
      std::puts("PASS native SL display release: a display retired by dynamic resolution is released off the present thread while Presents continue, and a runtime reset waits for that release");
    }

    // Idle display storage (deferred item 5, 10-31). A display unused for 2 s
    // (depth_display.inl, display_idle_ms) is released, so VRAM returns after
    // a resolution drop: until 10-31 the larger display stayed allocated
    // beside the smaller one until a third shape evicted it. A shape that
    // comes back sooner reuses its entry, so dynamic resolution alternating
    // between two render sizes never reallocates.
    void run_display_idle_release() {
      const auto display = reinterpret_cast<bool (*)(api::effect_runtime *, std::uint64_t *)>(
        GetProcAddress(GetModuleHandleW(L"SunshineSBSTest.addon64"), "SunshineStreamlineTestDisplay"));
      require(display != nullptr, "The test add-on exports no active display texture");
      const auto active_texture = [&] {
        std::uint64_t texture{};
        require(display(observed.runtime, &texture) && texture, "The test add-on names no active display texture");
        return texture;
      };
      // A sentinel whose release never waits for a gate (the texture's last
      // Release may run on the present thread at teardown).
      const auto watch = [&](std::uint64_t texture) {
        auto *sentinel = new release_sentinel;  // Never freed, as above.
        SetEvent(sentinel->gate);
        checked(reinterpret_cast<ID3D12Resource *>(texture)->SetPrivateDataInterface(release_sentinel_guid, sentinel),
          "Attach a release sentinel to a display texture");
        sentinel->Release();
        return sentinel;
      };
      const auto show = [&](auto *target, const char *label) {
        selected = target;
        active_area = {0, 0, target->width, target->height};
        settle(label);
      };
      auto *small = first.get();
      show(small, "SL-display-idle-small");
      const auto small_texture = active_texture();
      resized_targets.push_back(target_uav(first->width + 64, first->height + 32, 0));
      auto *large = resized_targets.back().get();
      show(large, "SL-display-idle-large");
      const auto large_texture = active_texture();
      require(large_texture != small_texture, "A larger render size did not get a display of its own");
      auto *large_released = watch(large_texture);
      // Up, then down: the smaller display is reused at once, and the larger
      // one is released off the present thread once unused for the idle
      // period, while Presents go on.
      const auto dropped = clock.now();
      show(small, "SL-display-idle-dropped");
      require(active_texture() == small_texture, "Returning to the earlier render size reallocated its display");
      while (!large_released->released && clock.now() - dropped < 8000) present_frame();
      const auto released_ms = clock.now() - dropped;
      std::printf("MEASURE native-provider display-idle released_ms=%llu\n", static_cast<unsigned long long>(released_ms));
      require(large_released->released, "A display unused since a resolution drop was never released (its VRAM stayed allocated)");
      require(large_released->thread != large_released->present_thread, "An idle display was released on the present thread");
      require(released_ms >= 1900, "A display was released before it was unused for the idle period");
      require(active_texture() == small_texture, "The active display changed while an idle one was released");
      // Dynamic resolution between two render sizes, each shown for less
      // than the idle period: both displays stay (no allocation per change).
      // A fixed count of changes, small first, so the run ends on the small
      // size the next step keeps and every run makes the same display
      // changes, which the trace gate compares (11-01, F1: a 4.5 s time
      // bound made 9 or 10 changes by machine load). Each size is shown for
      // 300 ms of Presents after it settled, so the 9 changes outlast the
      // 2 s idle period (depth_display.inl display_idle_ms) while each
      // display is reused within it.
      show(large, "SL-display-oscillation-large");
      const auto oscillating_large = active_texture();
      auto *small_kept = watch(small_texture);
      auto *large_kept = watch(oscillating_large);
      constexpr unsigned changes = 9;
      const auto oscillation_start = clock.now();
      for (unsigned change = 0; change != changes; ++change) {
        show(change % 2 ? large : small, "SL-display-oscillation");
        require(active_texture() == (change % 2 ? oscillating_large : small_texture),
          "Dynamic resolution between two render sizes reallocated a display");
        for (const auto next = clock.now() + 300; clock.now() < next;) present_frame();
      }
      const auto oscillation_ms = clock.now() - oscillation_start;
      require(!small_kept->released && !large_kept->released,
        "Dynamic resolution between two render sizes released a display it kept using");
      require(oscillation_ms > 2000, "The display oscillation did not outlast the idle period");
      std::printf("MEASURE native-provider display-oscillation changes=%u ms=%llu\n", changes,
        static_cast<unsigned long long>(oscillation_ms));
      show(small, "SL-display-idle-done");
      std::puts("PASS native SL display idle release: a display unused for 2 s after a resolution drop is released off the present thread; render sizes alternating faster keep both displays");
    }

    // A failed display copy at a new render size holds the retained copy
    // (F64, 11-01). The copy is made into the other retained display or a
    // new one, which becomes the active display only once the copy
    // succeeded, so a failed copy leaves the shown display and the retained
    // copy as they were (decide_failed_copy, retained_after_failed_copy).
    // Until 11-01 the active display switched and the cache was dropped
    // before the copy, so a consumer failure at a render-size step (a busy
    // queue-order lock, an observation loss) was a mono Present. The test
    // add-on refuses one copy, which then records nothing, as a consumer
    // refusal does: at the size the other retained display has (the
    // oscillation above kept it), then at a size that allocates.
    void run_display_failed_copy() {
      const auto module = GetModuleHandleW(L"SunshineSBSTest.addon64");
      const auto display = reinterpret_cast<bool (*)(api::effect_runtime *, std::uint64_t *)>(
        GetProcAddress(module, "SunshineStreamlineTestDisplay"));
      const auto refuse = reinterpret_cast<bool (*)(bool)>(GetProcAddress(module, "SunshineStreamlineTestRefuseNextDisplayCopy"));
      require(display && refuse, "The test add-on exports no display test hooks");
      const auto active_texture = [&] {
        std::uint64_t texture{};
        require(display(observed.runtime, &texture) && texture, "The test add-on names no active display texture");
        return texture;
      };
      const auto show = [&](uav_target *target, const char *label) {
        selected = target;
        active_area = {0, 0, target->width, target->height};
        return settle(label);
      };
      const auto failed_copy = [&](uav_target *target, const char *label, const char *recovered) {
        using sunshine_game3d::source_slot;
        const auto before = inspect();
        const auto shown = active_texture();
        require(!refuse(true), "A refused display copy was pending before its case");
        selected = target;
        active_area = {0, 0, target->width, target->height};
        // The frame's SR copy is refused by the test add-on: permitted, not owed.
        render_tracked_depth = [&] { draw_frame(); permitted_supply(game3d_continuity::generic_boundary | game3d_continuity::sr_evaluate); };
        present_frame();
        render_tracked_depth = [&] { evaluated_frame(); };
        require(!refuse(false), "The provider attempted no display copy of the new render size");
        const auto s = inspect();
        log_status(label, s);
        require(s.ready() && s.source.ready && s.source.reused_depth && s.source.current.capture == before.source.current.capture,
          "A failed display copy at a new render size did not hold the retained copy (the Present was mono)");
        require(active_texture() == shown, "A failed display copy changed the active display");
        require_record(label, source_slot::scene_depth, source_slot::scene_depth, sunshine_game3d::source_state::held, "retained_copy");
        show(target, recovered);
        require(active_texture() != shown, "The render size's first successful copy did not change the active display");
      };
      auto *small = first.get(), *large = resized_targets.back().get();
      show(small, "SL-display-failed-copy-seed");
      failed_copy(large, "SL-display-failed-copy-switch", "SL-display-failed-copy-switch-recovered");
      resized_targets.push_back(target_uav(first->width + 128, first->height + 96, 0));
      failed_copy(resized_targets.back().get(), "SL-display-failed-copy-new", "SL-display-failed-copy-new-recovered");
      show(small, "SL-display-failed-copy-done");
      std::puts("PASS native SL display failed copy: a failed copy at a new render size, into the other retained display or a new one, holds the retained copy on the shown display");
    }

    // The provider's last display once its API source is gone (F25, 11-01):
    // after the association lapses the provider binds nothing (Generic takes
    // DEPTH), and its display is released once unbound for the idle period,
    // off the present thread. Until 11-01 the active display counted as in
    // use for the rest of the session.
    void run_display_source_gone() {
      const auto display = reinterpret_cast<bool (*)(api::effect_runtime *, std::uint64_t *)>(
        GetProcAddress(GetModuleHandleW(L"SunshineSBSTest.addon64"), "SunshineStreamlineTestDisplay"));
      require(display != nullptr, "The test add-on exports no active display texture");
      selected = first.get();
      active_area = {0, 0, selected->width, selected->height};
      settle("SL-display-gone-seed");
      std::uint64_t texture{};
      require(display(observed.runtime, &texture) && texture, "The test add-on names no active display texture");
      auto *sentinel = new release_sentinel;  // Never freed, as in run_display_idle_release.
      SetEvent(sentinel->gate);
      checked(reinterpret_cast<ID3D12Resource *>(texture)->SetPrivateDataInterface(release_sentinel_guid, sentinel),
        "Attach a release sentinel to the active display texture");
      sentinel->Release();
      // No frame: the SR source stops, and its association lapses.
      render_tracked_depth = {};
      const auto stopped = clock.now();
      while (!sentinel->released && clock.now() - stopped < 8000) present_frame();
      const auto released_ms = clock.now() - stopped;
      std::printf("MEASURE native-provider display-gone released_ms=%llu\n", static_cast<unsigned long long>(released_ms));
      require(sentinel->released, "The provider's last display stayed allocated after its API source was gone");
      require(sentinel->thread != sentinel->present_thread, "The provider's last display was released on the present thread");
      require(released_ms >= sunshine_freshness::association_ms + 1900,
        "The provider's display was released before it was unbound for the idle period");
      // The source resumes: until the provider shows depth again its SR
      // depth is permitted, not owed (a new display is allocated).
      render_tracked_depth = [&] { draw_frame(); permitted_supply(game3d_continuity::generic_boundary | game3d_continuity::sr_evaluate); };
      for (const auto until = clock.now() + 15000; clock.now() < until;) {
        present_frame();
        if (const auto s = inspect(); active(s) && !s.source.reused_depth) break;
      }
      render_tracked_depth = [&] { evaluated_frame(); };
      settle("SL-display-gone-recovered");
      std::puts("PASS native SL display source gone: the provider's last display is released off the present thread once Generic owns DEPTH for the idle period, and a resuming source shows depth again");
    }

    // The public tag 23 UI hook with one Resource type, then the offscreen UI
    // layer, over the FG cases' real frames.
    void run_ui_hook(std::uint32_t resource_type) {
      using namespace sunshine_streamline;
      const auto real_frame = [this] { real_fg_frame(); };
      namespace dump = ::game3d_debug;
      const auto hook_directory = runtime_directory / ("ui-hook-type-" + std::to_string(resource_type));
      std::filesystem::create_directories(hook_directory);
      // At-call ownership must freeze this mask before the game reuses its
      // allocation. Only the public SDK tag is offered to the loaded add-on.
      com_ptr<ID3D12Resource> mask, before_upload, after_upload;
      D3D12_RESOURCE_DESC desc{};
      desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      desc.Width = width; desc.Height = height;
      desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
      desc.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
      desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      const auto heap = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
      checked(game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(mask.put())), "Create tagged BGRA allocation");
      std::vector<std::uint8_t> expected(size_t(width) * height * 4), overwritten(expected.size());
      unsigned covered{};
      for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) {
        const auto offset = (size_t(y) * width + x) * 4;
        const bool ui = x >= width / 3 && x < width / 2 && y >= height / 4 && y < height * 3 / 4;
        const std::uint8_t levels[]{1, 64, 255}; covered += ui;
        expected[offset] = static_cast<std::uint8_t>((x * 3 + y * 7 + 17) & 255);
        expected[offset + 1] = static_cast<std::uint8_t>((x * 11 + y * 5 + 31) & 255);
        expected[offset + 2] = static_cast<std::uint8_t>((x * 19 + y * 13 + 47) & 255);
        expected[offset + 3] = ui ? levels[(x + y) % 3] : 0;
        for (unsigned c = 0; c < 3; ++c) overwritten[offset + c] = 255 - expected[offset + c];
        overwritten[offset + 3] = 255;
      }
      require(covered && covered < width * height, "Public UI hook fixture has no selective alpha");
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT before_footprint{}, after_footprint{};
      fill_upload(before_upload, desc, expected.data(), before_footprint);
      fill_upload(after_upload, desc, overwritten.data(), after_footprint);
      // An offscreen UI layer as Frostbite and Unreal's HDR UI composite draw
      // it: output resolution, cleared to transparent black every frame, then UI.
      com_ptr<ID3D12Resource> layer, layer_upload;
      com_ptr<ID3D12DescriptorHeap> layer_heap;
      auto layer_desc = desc;
      layer_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      layer_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      checked(game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &layer_desc,
        D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(layer.put())), "Create offscreen UI layer");
      D3D12_DESCRIPTOR_HEAP_DESC layer_heap_desc{};
      layer_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; layer_heap_desc.NumDescriptors = 1;
      checked(game->CreateDescriptorHeap(&layer_heap_desc, IID_PPV_ARGS(layer_heap.put())), "Create UI layer RTV heap");
      const auto layer_rtv = layer_heap->GetCPUDescriptorHandleForHeapStart();
      game->CreateRenderTargetView(layer.p, nullptr, layer_rtv);
      // Translucent UI tinted brighter than white: green 200 over alpha 160 lies
      // above its alpha but within twice it, as Stellar Blade's pulsing markers.
      std::vector<std::uint8_t> layer_pattern(size_t(width) * height * 4);
      for (unsigned y = height / 8; y < height / 4; ++y) for (unsigned x = width / 8; x < width / 4; ++x) {
        const auto offset = (size_t(y) * width + x) * 4;
        layer_pattern[offset] = static_cast<std::uint8_t>((x * 5 + y) & 255);
        layer_pattern[offset + 1] = 200;
        layer_pattern[offset + 2] = static_cast<std::uint8_t>((y * 3) & 255);
        layer_pattern[offset + 3] = 160;
      }
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT layer_footprint{};
      fill_upload(layer_upload, layer_desc, layer_pattern.data(), layer_footprint);
      // The same content with straight alpha: color far beyond twice its alpha,
      // as in a scene buffer rather than UI blended over transparent black.
      auto straight_pattern = layer_pattern;
      for (size_t offset = 0; offset < straight_pattern.size(); offset += 4)
        if (straight_pattern[offset + 3]) straight_pattern[offset + 3] = 40;
      com_ptr<ID3D12Resource> straight_upload;
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT straight_footprint{};
      fill_upload(straight_upload, layer_desc, straight_pattern.data(), straight_footprint);
      bool straight_layer = false;
      // The same content opaque everywhere, as a splash drawn into the layer.
      auto opaque_pattern = layer_pattern;
      for (size_t offset = 3; offset < opaque_pattern.size(); offset += 4) opaque_pattern[offset] = 255;
      com_ptr<ID3D12Resource> opaque_upload;
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT opaque_footprint{};
      fill_upload(opaque_upload, layer_desc, opaque_pattern.data(), opaque_footprint);
      bool opaque_layer = false;
      const auto copy = [&](ID3D12GraphicsCommandList *list, ID3D12Resource *upload,
                            const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &footprint) {
        transition(list, mask.p, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION from{}, to{};
        from.pResource = upload; from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; from.PlacedFootprint = footprint;
        to.pResource = mask.p; to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        transition(list, mask.p, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
      };
      struct restore_callback {
        std::function<void()> &target;
        std::function<void()> previous;
        ~restore_callback() { target = std::move(previous); }
      } restore{render_tracked_depth, render_tracked_depth};
      const auto draw_layer = [&] {
        // The game records through ReShade's command-list proxy, so its clear
        // event fires; the unwrapped native list would bypass it.
        auto *game_list = commands.p;
        const float transparent[4]{};
        game_list->ClearRenderTargetView(layer_rtv, transparent, 0, nullptr);
        transition(game_list, layer.p, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION layer_from{}, layer_to{};
        layer_from.pResource = opaque_layer ? opaque_upload.p : straight_layer ? straight_upload.p : layer_upload.p;
        layer_from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        layer_from.PlacedFootprint = opaque_layer ? opaque_footprint : straight_layer ? straight_footprint : layer_footprint;
        layer_to.pResource = layer.p; layer_to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        game_list->CopyTextureRegion(&layer_to, 0, 0, 0, &layer_from, nullptr);
        transition(game_list, layer.p, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
      };
      render_tracked_depth = [&] {
        real_frame();
        auto *list = reinterpret_cast<ID3D12GraphicsCommandList *>(game_native_command);
        copy(list, before_upload.p, before_footprint);
        draw_layer();
        abi_v2::resource resource{}; resource.base = {nullptr, resource_guid, 1};
        resource.type = resource_type; resource.native = mask.p; resource.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        resource.width = width; resource.height = height; resource.native_format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
        resource.mip_levels = resource.array_layers = 1;
        const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 23, 0, {0, 0, width, height}};
        require(last_token && (sl.frame_tag ? sl.frame_tag(*last_token, fg_viewport, &tag, 1, list) :
            sl.global_tag(fg_viewport, &tag, 1, list)) == 0,
          "Public UI tag changed the synthetic SDK result");
        copy(list, after_upload.p, after_footprint);
      };
      for (unsigned i = 0; i < 8; ++i) { present_frame(); }
      // The tag is a declared source: its first valid selective sample accepts
      // it (A1), from the render after that sample is read. A few sample
      // intervals pass before the dump.
      for (const auto until = clock.now() + 500; clock.now() < until;) { present_frame(); }

      struct mailbox {
        HANDLE handle{};
        dump::shared_state_t *state{};
        std::uint64_t request{};
        ~mailbox() {
          if (state) {
            if (request) InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&state->released_id), request);
            UnmapViewOfFile(state);
          }
          if (handle) CloseHandle(handle);
        }
      } box;
      const auto name = std::wstring(dump::mapping_prefix) + std::to_wstring(GetCurrentProcessId());
      box.handle = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
      require(box.handle != nullptr, "Loaded add-on did not publish its production Dump3D mailbox");
      box.state = static_cast<dump::shared_state_t *>(MapViewOfFile(box.handle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(dump::shared_state_t)));
      require(box.state && box.state->signature == dump::magic && box.state->protocol_version == dump::version,
        "Production Dump3D mailbox is incompatible");
      FILETIME created{}, exited{}, kernel{}, user{};
      require(GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user), "Identify actual dump consumer");
      box.state->consumer_pid = GetCurrentProcessId();
      box.state->consumer_creation_time = (std::uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
      box.state->consumer_nonce = 0x5549484f4f4bULL;
      box.request = box.state->request_id + 1;
      InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->request_id), box.request);
      const auto until = clock.wall_now() + 10000;
      while (std::uint64_t(InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->response_id), 0, 0)) != box.request && clock.wall_now() < until) {
        present_frame();
      }
      require(box.state->response_id == box.request && box.state->response.result == dump::status::complete &&
          box.state->response.json_bytes <= dump::max_json_bytes && box.state->response.texture_count <= dump::max_textures,
        "Production Dump3D did not complete the public UI hook capture");
      const auto metadata = nlohmann::json::parse(std::string(box.state->json, box.state->response.json_bytes));
      {
        std::ofstream manifest(hook_directory / "ui-hook-producer-metadata.json");
        manifest << metadata.dump(2) << '\n';
        require(manifest.good(), "Write actual public UI hook provenance");
      }
      // Auto validates every admitted candidate on the GPU and consumes the
      // resolved R32 mask through its red channel (mask channel 1).
      const auto &origin = metadata.at("ui_source");
      const auto &replay = metadata.at("replay");
      // S3's frame identity and rule H2 were removed: the dump carries neither
      // their stamps, proposals and still flag nor the identity shadow.
      {
        const auto &detection = replay.at("ui_detection");
        require(!detection.contains("stamps") &&
            !detection.contains("identity_bits") && !detection.contains("still_bits") && !origin.contains("identity_shadow"),
          ("The dump kept removed S3 or H2 fields: " + detection.dump()).c_str());
      }
      bool tag23_candidate = false;
      for (const auto &candidate : origin.value("candidates", nlohmann::json::array()))
        tag23_candidate |= candidate.at("source") == "sl_ui_color_alpha" && candidate.at("tag_type") == 23 &&
          candidate.at("channel") == "alpha" && candidate.at("format") == 87 &&
          candidate.at("available_for_detection") == true &&
          candidate.at("source_native") == reinterpret_cast<std::uint64_t>(mask.p);
      require(origin.at("source") == "automatic_candidate_set" && tag23_candidate &&
          replay.at("source_alpha_ui") == true && replay.at("ui_alpha_source") == "ui_source_color" &&
          replay.at("ui_constant_binding").at("uint32")[3] == 1,
        "Public UI hook did not offer the actual tag23 alpha source to automatic detection");
      // The tagged UIColorAndAlpha and the offscreen UI layer are offered side
      // by side from the first frame, each in its own slot (E1): the stored
      // flags describe the layer slot (the premultiplied bound, 1), and the
      // accepted tag decides.
      namespace candidate = sunshine_game3d::ui_detection::candidate;
      const auto &tag_detection = replay.at("ui_detection");
      if (tag_detection.at("ran_or_held") == "inactive" ||
          (tag_detection.at("candidates").get<unsigned>() & (candidate::ui_color | candidate::layer)) !=
            (candidate::ui_color | candidate::layer) ||
          !(tag_detection.at("accepted").get<unsigned>() & candidate::ui_color) ||
          (tag_detection.at("flags").get<unsigned>() & ~sunshine_game3d::ui_detection::per_frame_sample) !=
            sunshine_game3d::ui_detection::stored_premultiplied)
        throw std::runtime_error("A tagged UIColorAndAlpha did not reach detection accepted beside the layer: " + tag_detection.dump());
      bool optional = false;
      for (const auto &entry : metadata.at("optional_captures")) if (entry.at("artifact_id") == 10) {
        if (entry.value("status", std::string{}) != "captured" || !entry.contains("capture_diagnostic"))
          throw std::runtime_error("Public UI hook optional tag23 was not captured: " + entry.dump());
        const auto &attempt = entry.at("capture_diagnostic");
        if (!(attempt.at("format") == 90 && attempt.at("flags") == 4 && attempt.at("native_state") == 8 &&
            attempt.at("copy_state") == 192 && attempt.at("used_observed_state") == true))
          throw std::runtime_error("Public UI hook dump lost its actual typeless source/state provenance: " + entry.dump());
        optional = true;
      }
      require(optional, "Production dump omitted the observed tag23 capture");
      // The census copies the layer before its next clear: the previous frame's
      // UI. The frame's list ran on the presenting queue, the dump's own, so
      // the copy is read in queue order once its submission was seen and its
      // list reset (ordering proven), at least one Present after the copy.
      char layer_source[24];
      std::snprintf(layer_source, sizeof(layer_source), "0x%llx", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(layer.p)));
      unsigned layer_artifact{};
      const auto &first_census = metadata.at("ui_layer_census");
      for (const auto &entry : first_census.at("candidates"))
        if (entry.at("source") == layer_source && entry.at("captured") == true && entry.at("dxgi_format") == 28 &&
            entry.at("width") == width && entry.at("height") == height && entry.at("clears_while_armed") >= 1 &&
            entry.at("status") == "captured_before_clear" && entry.at("read_order") == "queue" &&
            entry.at("fence_value") == 0 && entry.at("presents_since_copy") >= 1 && entry.at("unordered_reason").is_null())
          layer_artifact = entry.at("artifact_id");
      if (!layer_artifact || first_census.at("ordering") != "proven" || first_census.at("settled") != true ||
          first_census.at("wait_ms") >= sunshine_game3d::ui_layer::census_wait_ms)
        throw std::runtime_error("Dump census missed the offscreen UI layer or read it without queue order: " + first_census.dump());
      // No S3 ticket remains on the census copy or an offered candidate.
      for (const auto &entry : metadata.at("ui_layer_census").at("candidates"))
        require(!entry.contains("ticket"), ("The dump census copy kept its removed S3 ticket: " + entry.dump()).c_str());
      for (const auto &candidate : origin.at("candidates"))
        require(!candidate.contains("ticket"), ("An offered candidate kept its removed S3 ticket: " + candidate.dump()).c_str());
      bool layer_bytes = false;
      for (unsigned i = 0; i < box.state->response.texture_count; ++i) {
        const auto &item = box.state->response.textures[i];
        if (unsigned(item.kind) != layer_artifact) continue;
        require(item.dxgi_format == DXGI_FORMAT_R8G8B8A8_UNORM && item.width == width && item.height == height,
          "Offscreen UI layer copy changed format or extent");
        com_ptr<ID3D12Resource> copied;
        checked(game->OpenSharedHandle(reinterpret_cast<HANDLE>(item.handle), IID_PPV_ARGS(copied.put())), "Open UI layer copy");
        require(read(copied.p, D3D12_RESOURCE_STATE_COMMON) == layer_pattern, "Offscreen UI layer copy is not the drawn layer");
        layer_bytes = true;
      }
      require(layer_bytes, "Dump omitted the captured offscreen UI layer");
      std::array<com_ptr<ID3D12Resource>, 2> retained;
      std::array<std::vector<std::uint8_t>, 2> retained_bytes;
      unsigned retained_count{};
      bool consumed = false, tagged = false;
      for (unsigned i = 0; i < box.state->response.texture_count; ++i) {
        const auto &item = box.state->response.textures[i];
        const auto kind = unsigned(item.kind);
        if (kind != unsigned(dump::artifact::ui_source_color) && kind != 10) continue;
        const bool resolved = kind == unsigned(dump::artifact::ui_source_color);
        require(item.dxgi_format == (resolved ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM) &&
          item.width == width && item.height == height, "Public UI hook dump changed typed extent");
        require(retained_count < retained.size(), "Public UI hook dump repeated a requested artifact");
        auto &texture = retained[retained_count];
        checked(game->OpenSharedHandle(reinterpret_cast<HANDLE>(item.handle), IID_PPV_ARGS(texture.put())), "Open production UI snapshot");
        const auto bytes = read(texture.p, D3D12_RESOURCE_STATE_COMMON);
        if (resolved) {
          // The resolved mask is the winning candidate's own alpha, alpha/255.
          require(bytes.size() == expected.size(), "Resolved UI mask changed extent");
          bool exact = true;
          for (size_t pixel = 0; pixel * 4 < expected.size(); ++pixel) {
            float value{}; std::memcpy(&value, bytes.data() + pixel * 4, sizeof(value));
            exact &= std::abs(value - float(expected[pixel * 4 + 3]) / 255.f) <= 1e-6f;
          }
          require(exact, "Resolved automatic UI mask did not reproduce the pre-overwrite tag23 alpha");
        } else {
          require(bytes == expected, "Public UI hook captured post-tag overwrite or changed alpha/RGB bytes");
        }
        const auto path = hook_directory / (kind == 10 ? "ui-hook-tag23.bin" : "ui-hook-consumed.bin");
        sunshine_parity::write_bytes(path, bytes.data(), bytes.size());
        retained_bytes[retained_count++] = bytes;
        consumed |= resolved; tagged |= kind == 10;
      }
      require(consumed && tagged && read(mask.p) == overwritten,
        "Hook regression lacks both snapshots or the game allocation was not overwritten after the tag");
      InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->released_id), box.request);
      present_frame();
      for (unsigned i = 0; i != retained_count; ++i)
        require(read(retained[i].p, D3D12_RESOURCE_STATE_COMMON) == retained_bytes[i],
          "Host acknowledgement or later game write changed UI snapshot");

      // Draws for a while (a second of game time by default), then dumps; the
      // caller releases the dump.
      const auto dump_after_layer_frames = [&](std::uint64_t draw_ms = 1000) {
        for (const auto until = clock.now() + draw_ms; clock.now() < until;) { present_frame(); }
        box.request = box.state->request_id + 1;
        InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->request_id), box.request);
        for (const auto until = clock.wall_now() + 10000;
             std::uint64_t(InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->response_id), 0, 0)) != box.request &&
             clock.wall_now() < until;) { present_frame(); }
        require(box.state->response_id == box.request && box.state->response.result == dump::status::complete &&
            box.state->response.json_bytes <= dump::max_json_bytes && box.state->response.texture_count <= dump::max_textures,
          "Production Dump3D did not complete the offscreen UI layer capture");
        return nlohmann::json::parse(std::string(box.state->json, box.state->response.json_bytes));
      };
      // D3D12 reads back the decision texels: the tagged UI color's nearly
      // opaque pixels (texel 4), the layer's own counts (texel 7) and the H1
      // texel 10. Nothing claims here, so no evidence pass runs and texels 5
      // and 6 read as not measured; the layer's claim below measures them.
      {
        unsigned opaque{};
        for (size_t offset = 3; offset < expected.size(); offset += 4) opaque += expected[offset] == 255;
        const auto tagged_metadata = dump_after_layer_frames();
        InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->released_id), box.request);
        present_frame();
        const auto &automatic = tagged_metadata.at("replay").at("source_alpha_auto");
        const auto &sampled = automatic.at("sampled_evidence");
        const auto &scene = sampled.at("scene");
        if (!(sampled.at("candidates").get<unsigned>() & candidate::ui_color) || sampled.at("alpha_opaque").size() != 2 ||
            sampled.at("alpha_opaque")[1] != opaque || sampled.at("alpha_opaque")[0] != 0u || !opaque ||
            !(sampled.at("accepted").get<unsigned>() & candidate::ui_color) || automatic.at("sampled_source") != 2u ||
            !(sampled.at("candidates").get<unsigned>() & candidate::layer) || !sampled.at("layer").contains("opaque") ||
            automatic.contains("scene_shadow") || automatic.at("scene_guard").at("hidden") != false ||
            automatic.at("scene_guard").at("pre_ui") != false || scene.at("ran") != false || !scene.contains("verdict") ||
            !scene.contains("n") || !scene.contains("d") || !sampled.at("pre_ui_scene").contains("valid") ||
            !sampled.at("pre_ui_scene").contains("image") || !sampled.contains("inferred_opaque") || !sampled.contains("claims") ||
            sampled.at("h1").at("applied") != false || sampled.at("h1").at("winner") != 2u || automatic.at("sampled_source") == 8u ||
            !sampled.at("one_way").contains("strong") || !sampled.at("one_way").contains("contradicted") ||
            sampled.at("reason") != "decided" || sampled.at("refused") != "none" || sampled.at("reused") != false ||
            // Rule H2 (fix 2) was removed with its fields.
            automatic.contains("still_screen") || sampled.contains("still_short_ms") ||
            tagged_metadata.at("replay").at("ui_detection").contains("still_bits"))
          throw std::runtime_error("D3D12 lost a decision texel, measured without a claim or kept a removed field: " +
            automatic.dump());
        evidence << "d3d12-decision-texels opaque_ui_color=" << opaque << " scene_ran=" << scene.at("ran") << '\n';
      }
      // Once tag 23 stops, the offscreen layer is the remaining candidate: live
      // tracking copies it before each clear, and once accepted it decides
      // while premultiplied (V1), tint included.
      render_tracked_depth = [&] { real_frame(); draw_layer(); };
      // H1 on D3D12 (docs/reshade-sbs.md, hidden-scene evidence): unless its
      // selective frames already earned it acceptance, the layer is opaque
      // everywhere over a flat presented frame that shows none of the depth's
      // edges, as a splash: an informative full claim (b). The scene guard
      // holds the hidden verdict after two samples and the frame is full-frame
      // UI (8). The claim makes the evidence passes run, actionably, so D3D12
      // reads back texel 5 (the presented frame) and texel 6 (the layer as the
      // pre-UI scene image) here, accepted layer or not.
      {
        const auto pixel_bytes = source_bytes.size() / (size_t(width) * height);
        std::vector<std::uint8_t> flat_bytes(source_bytes.size());
        for (size_t offset = 0; offset < flat_bytes.size(); offset += pixel_bytes)
          std::memcpy(flat_bytes.data() + offset, source_bytes.data(), pixel_bytes);
        com_ptr<ID3D12Resource> flat_upload;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT flat_footprint{};
        fill_upload(flat_upload, backbuffers[0]->GetDesc(), flat_bytes.data(), flat_footprint);
        struct presented_scope {
          com_ptr<ID3D12Resource> &upload, &other;
          D3D12_PLACED_SUBRESOURCE_FOOTPRINT &footprint, &other_footprint;
          bool &opaque;
          presented_scope(com_ptr<ID3D12Resource> &u, com_ptr<ID3D12Resource> &o, D3D12_PLACED_SUBRESOURCE_FOOTPRINT &f,
              D3D12_PLACED_SUBRESOURCE_FOOTPRINT &of, bool &layer): upload(u), other(o), footprint(f), other_footprint(of), opaque(layer) {
            std::swap(upload.p, other.p); std::swap(footprint, other_footprint); opaque = true;
          }
          ~presented_scope() { std::swap(upload.p, other.p); std::swap(footprint, other_footprint); opaque = false; }
        } flat_frame{source_upload, flat_upload, source_footprint, flat_footprint, opaque_layer};
        const auto hidden_metadata = dump_after_layer_frames();
        const auto &automatic = hidden_metadata.at("replay").at("source_alpha_auto");
        const auto &hidden_sample = automatic.at("sampled_evidence");
        const auto &scene = hidden_sample.at("scene");
        const auto &pre_ui_scene = hidden_sample.at("pre_ui_scene");
        bool full_frame = false;
        for (unsigned i = 0; i < box.state->response.texture_count; ++i) {
          const auto &item = box.state->response.textures[i];
          if (unsigned(item.kind) != unsigned(dump::artifact::ui_source_color)) continue;
          com_ptr<ID3D12Resource> resolved;
          checked(game->OpenSharedHandle(reinterpret_cast<HANDLE>(item.handle), IID_PPV_ARGS(resolved.put())), "Open hidden-scene UI mask");
          const auto bytes = read(resolved.p, D3D12_RESOURCE_STATE_COMMON);
          full_frame = bytes.size() == size_t(width) * height * sizeof(float);
          for (size_t pixel = 0; full_frame && pixel * 4 < bytes.size(); ++pixel) {
            float value{}; std::memcpy(&value, bytes.data() + pixel * 4, sizeof(value));
            full_frame = value == 1.f;
          }
        }
        InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->released_id), box.request);
        present_frame();
        // An accepted layer (earned by its selective frames, here or in an
        // earlier pass of this hook) is the S1 winner, flat at any coverage
        // (source 10), which H1 relabels 8 under a held hidden verdict
        // (selection revision 10: it pins at weight 1 either way, P1).
        const bool accepted_layer = hidden_sample.at("accepted").get<unsigned>() & candidate::layer;
        const auto flags = hidden_metadata.at("replay").at("ui_detection").at("flags").get<unsigned>();
        if (!full_frame || hidden_sample.at("layer").at("opaque") != size_t(width) * height || scene.at("ran") != true ||
            !scene.contains("n") || !scene.contains("d") || pre_ui_scene.at("ran") != true || pre_ui_scene.at("image") != "layer" ||
            (accepted_layer ?
              hidden_sample.at("h1").at("winner") != sunshine_game3d::ui_detection::source_layer ||
                automatic.at("sampled_source") !=
                  (hidden_sample.at("h1").at("applied") == true ? 8u : sunshine_game3d::ui_detection::source_layer) :
              automatic.at("sampled_source") != 8u || automatic.at("scene_guard").at("hidden") != true ||
              hidden_sample.at("h1").at("applied") != true ||
              !(hidden_sample.at("claims").get<unsigned>() & candidate::layer) || scene.at("valid") != true ||
              scene.at("verdict") != "hidden" ||
              (flags & (sunshine_game3d::ui_detection::stored_mask | sunshine_game3d::ui_detection::per_frame_scene_hidden)) !=
                (sunshine_game3d::ui_detection::stored_premultiplied | sunshine_game3d::ui_detection::per_frame_scene_hidden)))
          throw std::runtime_error("D3D12 did not flatten the layer's claim over a hidden scene (H1): " + automatic.dump() +
            " full_frame=" + std::to_string(full_frame));
        evidence << "d3d12-h1-layer accepted_layer=" << accepted_layer << " sampled_source=" << automatic.at("sampled_source") <<
          " scene_guard_hidden=" << automatic.at("scene_guard").at("hidden") << " scene_n=" << scene.at("n") << " scene_d=" <<
          scene.at("d") << " pre_ui_n=" << pre_ui_scene.at("n") << " pre_ui_d=" << pre_ui_scene.at("d") << '\n';
      }
      // An inferred source: the layer is accepted by valid selective samples
      // over at least 2 s (A1), so it draws selectively for longer first.
      const auto layer_metadata = dump_after_layer_frames(2500);
      bool layer_offered = false, tag23_offered = false;
      for (const auto &candidate : layer_metadata.at("ui_source").value("candidates", nlohmann::json::array())) {
        layer_offered |= candidate.value("source", std::string{}) == "ui_layer" && candidate.at("available_for_detection") == true &&
          candidate.at("format") == DXGI_FORMAT_R8G8B8A8_UNORM;
        tag23_offered |= candidate.value("source", std::string{}) == "sl_ui_color_alpha";
      }
      if (!layer_offered || tag23_offered)
        throw std::runtime_error("Auto did not offer the live offscreen UI layer once tag 23 stopped: " + layer_metadata.at("ui_source").dump());
      // An 8-bit layer forwards its stored flags in its own slot: the
      // premultiplied bound (1).
      const auto &layer_detection = layer_metadata.at("replay").at("ui_detection");
      if (layer_detection.at("ran_or_held") == "inactive" || !(layer_detection.at("candidates").get<unsigned>() & candidate::layer) ||
          !(layer_detection.at("accepted").get<unsigned>() & candidate::layer) ||
          (layer_detection.at("flags").get<unsigned>() & ~sunshine_game3d::ui_detection::per_frame_sample) !=
            sunshine_game3d::ui_detection::stored_premultiplied ||
          !layer_metadata.at("replay").contains("ui_pin"))
        throw std::runtime_error("The offscreen UI layer did not reach detection accepted with flags 1: " + layer_detection.dump());
      // The layer is one frame late, but its mask is its raw alpha like every
      // other source: exactly the 160/255 rectangle, never a texel beyond it.
      const auto &pin = layer_metadata.at("replay").at("ui_pin");
      if (!pin.at("soft_pin_gain").get<unsigned>() || pin.contains("late_margin"))
        throw std::runtime_error("The native shader lost its soft pin marker or still records a late-layer margin: " + pin.dump());
      bool layer_mask = false;
      std::vector<float> layer_field;
      size_t masked{}, rectangle{};
      for (size_t pixel = 0; pixel * 4 < layer_pattern.size(); ++pixel) rectangle += layer_pattern[pixel * 4 + 3] != 0;
      for (unsigned i = 0; i < box.state->response.texture_count; ++i) {
        const auto &item = box.state->response.textures[i];
        const bool resolved_mask = unsigned(item.kind) == unsigned(dump::artifact::ui_source_color);
        if (!resolved_mask && unsigned(item.kind) != unsigned(dump::artifact::final_field)) continue;
        com_ptr<ID3D12Resource> resolved;
        checked(game->OpenSharedHandle(reinterpret_cast<HANDLE>(item.handle), IID_PPV_ARGS(resolved.put())), "Open layer UI mask or field");
        const auto bytes = read(resolved.p, D3D12_RESOURCE_STATE_COMMON);
        require(item.dxgi_format == DXGI_FORMAT_R32_FLOAT && bytes.size() == layer_pattern.size(), "Layer UI mask or field changed format or extent");
        if (!resolved_mask) {
          layer_field.resize(bytes.size() / sizeof(float));
          std::memcpy(layer_field.data(), bytes.data(), bytes.size());
          continue;
        }
        bool exact = true;
        masked = 0;
        for (size_t pixel = 0; pixel * 4 < layer_pattern.size(); ++pixel) {
          float value{}; std::memcpy(&value, bytes.data() + pixel * 4, sizeof(value));
          exact &= std::abs(value - float(layer_pattern[pixel * 4 + 3]) / 255.f) <= 1e-6f;
          masked += value != 0.f;
        }
        require(exact && masked == rectangle, "Resolved automatic UI mask is not the offscreen layer's raw alpha");
        layer_mask = true;
      }
      require(layer_mask && !layer_field.empty(), "Dump omitted the resolved UI mask or final field from the offscreen layer");
      // The rectangle lies on the UI plane, and the rows directly above and
      // below it keep the scene's own depth: no band of scene around the UI
      // is flattened (in columns the pin's collar and slope reach on).
      const unsigned left = width / 8, right = width / 4, top = height / 8, bottom = height / 4;
      const float plane = layer_field[size_t(height * 3 / 16) * width + width * 3 / 16];
      unsigned off_plane{}, scene_adjacent{};
      for (unsigned x = left; x < right; ++x) {
        for (unsigned y = top; y < bottom; ++y) off_plane += std::abs(layer_field[size_t(y) * width + x] - plane) * width > .5f;
        for (const unsigned y : {top - 1, bottom}) scene_adjacent += std::abs(layer_field[size_t(y) * width + x] - plane) * width > .5f;
      }
      if (off_plane || !scene_adjacent)
        throw std::runtime_error("The offscreen UI layer's raw alpha did not keep its UI on the plane beside an off-plane scene: off_plane=" +
          std::to_string(off_plane) + " scene_adjacent=" + std::to_string(scene_adjacent));
      evidence << "late-layer-raw-alpha masked=" << masked << " layer_texels=" << rectangle << " ui_off_plane=" << off_plane <<
        " scene_adjacent=" << scene_adjacent << '\n';
      InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->released_id), box.request);
      present_frame();

      // A layer with straight alpha is still offered but V1-invalid: it
      // neither decides nor blocks.
      straight_layer = true;
      const auto straight_metadata = dump_after_layer_frames();
      InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->released_id), box.request);
      straight_layer = false;
      present_frame();
      const auto &sampled = straight_metadata.at("replay").at("source_alpha_auto").at("sampled_evidence");
      if (!(sampled.at("candidates").get<unsigned>() & candidate::layer) || !sampled.at("layer").at("invalid").get<unsigned>() ||
          (sampled.at("valid_bits").get<unsigned>() & candidate::layer) ||
          straight_metadata.at("replay").at("source_alpha_auto").at("sampled_source") == sunshine_game3d::ui_detection::source_layer)
        throw std::runtime_error("The GPU admitted an offscreen layer with straight alpha: " + sampled.dump());
      // The live layer copy's queue facts on D3D12 (game3d_ui_layer.h, queue
      // order): each copy keeps the queue that ran it and is held until the
      // submission hook ran after its native call; one run on the presenting
      // queue is then in queue order; one run on a second queue is held
      // for the fence signal recorded after its submission, then until the CPU
      // sees that fence reach it, and only then offered (in fence order) while
      // the copy offered before it stays offered. The presenting queue never
      // waits for it: a Present while the second queue is gated completes at
      // once, and the schedule that froze Stellar Blade with frame generation
      // (10-06: the second queue waits for presenting-queue work queued after
      // the Present) runs at GPU speed.
      if (resource_type == 0) {
        using order = sunshine_game3d::ui_layer::read_order;
        const auto module = GetModuleHandleW(L"SunshineSBSTest.addon64");
        const auto live_state = reinterpret_cast<BOOL (*)(sunshine_game3d::ui_layer::test_live_state *)>(
          GetProcAddress(module, "SunshineUILayerTestLive"));
        require(live_state, "Test add-on lacks the live layer observer");
        const auto query = [&] {
          sunshine_game3d::ui_layer::test_live_state value;
          require(live_state(&value) && value.capture_id, "The live layer has no copy");
          return value;
        };
        const auto wait = [&](ID3D12CommandQueue *on) {
          checked(on->Signal(completion.p, ++fence_value), "Fence the layer list");
          checked(completion->SetEventOnCompletion(fence_value, completion_event), "Observe the layer list");
          require(WaitForSingleObject(completion_event, 3000) == WAIT_OBJECT_0, "The layer list exceeded three seconds");
        };
        bool skip_layer = false;
        // Presenting-queue work the game queues before a frame's list.
        std::function<void()> before_frame;
        render_tracked_depth = [&] {
          if (before_frame) before_frame();
          real_frame();
          if (!skip_layer) draw_layer();
        };
        for (unsigned i = 0; i != 4; ++i) { present_frame(); }
        // The copy ran in the frame's own list on the presenting queue before
        // its Present: same queue, and the count names the Present before it.
        auto live = query();
        require(live.in_order && live.presents_since_copy == 1 && live.executed_queue &&
            live.executed_queue == live.presenting_queue,
          "A layer copy executed before its Present was not an in-order copy of the Present its count names");
        require(live.order == unsigned(order::queue) && !live.fence_value,
          "A layer copy on the presenting queue was ordered by a fence instead of queue order");
        // Inside ReShade's execute event of the frame's list, before the
        // native call, its copy on the presenting queue is held too (a Present
        // on another thread would otherwise read it before its write reached
        // the queue) and the copy before it stays offered; once the call
        // returned the submission hook offers it in queue order, no fence.
        {
          const auto before_same = live;
          execute_probe = {};
          execute_probe.query = live_state;
          execute_probe.list = game_native_command;
          require(execute_probe.list, "The frame's native list is not known");
          reshade::register_event<reshade::addon_event::execute_command_list>(probe_execute);
          {
            struct unregister_probe {
              ~unregister_probe() {
                execute_probe.armed = false;
                reshade::unregister_event<reshade::addon_event::execute_command_list>(probe_execute);
              }
            } scope;
            execute_probe.armed = true;
            present_frame();
          }
          const auto &window = execute_probe.seen;
          require(execute_probe.probed && window.capture_id == before_same.capture_id + 1 && window.owing == 1 &&
              !window.awaiting && window.offered_id == before_same.offered_id,
            ("A layer copy on the presenting queue was offered before its native submission returned: probed=" +
              std::to_string(execute_probe.probed) + " owing=" + std::to_string(window.owing) + " offered=" +
              std::to_string(window.offered_id) + " captured=" + std::to_string(window.capture_id) + " before=" +
              std::to_string(before_same.offered_id)).c_str());
          live = query();
          require(!live.owing && !live.awaiting && live.offered_id == window.capture_id && live.in_order &&
              live.order == unsigned(order::queue) && !live.fence_value && live.presents_since_copy == 1 &&
              live.executed_queue == live.presenting_queue,
            ("A layer copy on the presenting queue was not offered in queue order once its native submission returned: "
              "owing=" + std::to_string(live.owing) + " offered=" + std::to_string(live.offered_id) + " order=" +
              std::to_string(live.order) + " presents_since_copy=" + std::to_string(live.presents_since_copy)).c_str());
        }
        // A layer list executed on a second direct queue: the add-on's
        // submission hook signals that queue's fence after it. The run's
        // first queue created mid-session: installing the native observer's
        // hook for it is an observation loss that refuses the next Present's
        // fresh copy, which holds the retained copy (decide_failed_copy), so
        // the continuity judge sees no loss there (known gap C3 until 10-26).
        com_ptr<ID3D12CommandQueue> second;
        D3D12_COMMAND_QUEUE_DESC second_desc{};
        second_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        checked(game->CreateCommandQueue(&second_desc, IID_PPV_ARGS(second.put())), "Second direct queue");
        // The list also executes a bundle after its clear, as bundle-heavy
        // engines do for their UI draws: the list keeps its own copy.
        com_ptr<ID3D12CommandAllocator> bundle_allocator;
        com_ptr<ID3D12GraphicsCommandList> bundle;
        checked(game->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_BUNDLE, IID_PPV_ARGS(bundle_allocator.put())), "Bundle allocator");
        checked(game->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_BUNDLE, bundle_allocator.p, nullptr, IID_PPV_ARGS(bundle.put())),
          "Bundle");
        checked(bundle->Close(), "Close the bundle");
        // Two foreign layer lists, so a second frame's copy can be recorded
        // while the first one's is still queued.
        struct foreign_list {
          com_ptr<ID3D12CommandAllocator> allocator;
          com_ptr<ID3D12GraphicsCommandList> list;
          bool open = true;
        };
        std::array<foreign_list, 2> foreign;
        for (auto &l : foreign) {
          checked(game->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(l.allocator.put())),
            "Foreign layer allocator");
          checked(game->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, l.allocator.p, nullptr, IID_PPV_ARGS(l.list.put())),
            "Foreign layer list");
        }
        const float transparent[4]{};
        // The layer's first clear after the last Present, recorded into a
        // foreign list (a new list is open; later ones are reset after their
        // queue completed), executed on the second queue behind gate's value.
        const auto run_foreign_on = [&](foreign_list &l, ID3D12Fence *gate, std::uint64_t value) {
          if (!l.open) {
            checked(l.allocator->Reset(), "Reset the foreign layer allocator");
            checked(l.list->Reset(l.allocator.p, nullptr), "Reset the foreign layer list");
          }
          l.open = false;
          l.list->ClearRenderTargetView(layer_rtv, transparent, 0, nullptr);
          l.list->ExecuteBundle(bundle.p);
          checked(l.list->Close(), "Close the foreign layer list");
          if (gate) checked(second->Wait(gate, value), "Gate the second queue");
          ID3D12CommandList *foreign_lists[]{l.list.p};
          second->ExecuteCommandLists(1, foreign_lists);
        };
        // Frames whose layer copies run on the presenting queue confirm the
        // layer again after a long Present; the next frame skips its own clear.
        const auto confirm = [&] {
          skip_layer = false;
          for (unsigned i = 0; i != 4; ++i) { present_frame(); }
          skip_layer = true;
        };
        // One frame's wall time, a MEASURE value: the verdicts below are
        // events (a gate still closed when a Present returned), not times.
        const auto timed_step = [&] {
          const auto start = clock.wall_now();
          present_frame();
          return clock.wall_now() - start;
        };
        // A fence the test signals from the CPU at open(), or after the limit
        // armed (arm), so a regression that waits on the GPU never strands a
        // queue; every exit opens it (to value).
        struct cpu_gate {
          com_ptr<ID3D12Fence> fence;
          HANDLE opened = CreateEventW(nullptr, TRUE, FALSE, nullptr);
          std::thread opener;
          std::uint64_t value = 1;
          void arm(DWORD limit_ms) {
            opener = std::thread([this, limit_ms] {
              WaitForSingleObject(opened, limit_ms);
              fence->Signal(value);
            });
          }
          void open() { if (opened) SetEvent(opened); }
          // Whether the gate's fence was still below its value (no CPU opened it).
          bool closed() const { return fence->GetCompletedValue() < value; }
          ~cpu_gate() {
            open();
            if (opener.joinable()) opener.join();
            if (fence.p) fence->Signal(value);
            if (opened) CloseHandle(opened);
          }
        };
        const auto make_gate = [&](cpu_gate &gate, const char *what) {
          require(gate.opened, "Gate event");
          checked(game->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(gate.fence.put())), what);
        };
        // Every exit clears the frame hooks and the deferred completion.
        struct clear_hooks {
          std::function<void()> &before, &after;
          bool &defer;
          ~clear_hooks() { before = {}; after = {}; defer = false; }
        } hooks{before_frame, after_present, defer_completion};
        // A regression that waits on the GPU (or on the CPU for the gated
        // work) would hold a Present until the gate opens at this real-time
        // limit: a Present that returned while its gate was still closed did
        // not wait (the event verdicts below; their times are MEASURE lines).
        constexpr DWORD gate_limit_ms = 1000;
        // --wall-clock (the weekly real-time lane) also keeps the old real-time
        // limits: half the gate's limit per Present or cycle. A stall that a
        // CPU rescue ends (the 10-05/10-06 design: a 1 s CPU watchdog released
        // its GPU wait; 1078 ms live in Stellar Blade) finishes inside every
        // hang bound, and only elapsed real time tells it from GPU speed. On
        // the game clock the times are MEASURE lines only (owner decision
        // 11-02), so that class is the weekly lane's to catch.
        const auto within_real_time_limit = [&](std::uint64_t elapsed_ms) {
          return clock.engaged() || elapsed_ms < gate_limit_ms / 2;
        };
        // Held, then offered: the second queue's copy waits for a gate. Inside
        // ReShade's execute event, after the add-on's own handler and before
        // the native call, the copy is held for its fence signal; once the
        // call returned its signal is recorded but the CPU sees the fence
        // below it, so it stays held and the previous copy stays offered. A
        // Present meanwhile reads that previous copy at once (no GPU wait). A
        // reset of its list right after the submission (legal while it runs)
        // keeps it held. Once the fence reached it, the next Present offers
        // it in fence order.
        skip_layer = true;
        const auto before_held = query();
        std::uint64_t held_present_ms{}, held_fence_value{};
        com_ptr<ID3D12CommandAllocator> reset_allocator;
        checked(game->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(reset_allocator.put())),
          "Allocator for the early list reset");
        {
          cpu_gate gate;
          make_gate(gate, "Second-queue gate");
          execute_probe = {};
          execute_probe.query = live_state;
          reshade::register_event<reshade::addon_event::execute_command_list>(probe_execute);
          {
            struct unregister_probe {
              ~unregister_probe() {
                execute_probe.armed = false;
                reshade::unregister_event<reshade::addon_event::execute_command_list>(probe_execute);
              }
            } scope;
            execute_probe.armed = true;
            run_foreign_on(foreign[0], gate.fence.p, 1);
          }
          const auto submitted = query();
          const auto &window = execute_probe.seen;
          require(execute_probe.probed && window.capture_id == before_held.capture_id + 1 && window.owing == 1 &&
              window.offered_id == before_held.offered_id && window.offered_id != window.capture_id,
            ("A second-queue layer copy was offered before its fence signal was recorded: probed=" +
              std::to_string(execute_probe.probed) + " owing=" + std::to_string(window.owing) + " offered=" +
              std::to_string(window.offered_id) + " captured=" + std::to_string(window.capture_id) + " before=" +
              std::to_string(before_held.offered_id)).c_str());
          require(!submitted.owing && submitted.awaiting == 1 && submitted.capture_id == window.capture_id &&
              submitted.offered_id == before_held.offered_id && submitted.order == unsigned(order::queue),
            ("A second-queue layer copy was offered before the CPU saw its fence reach the value signalled after it: "
              "owing=" + std::to_string(submitted.owing) + " awaiting=" + std::to_string(submitted.awaiting) +
              " offered=" + std::to_string(submitted.offered_id)).c_str());
          gate.arm(gate_limit_ms);
          held_present_ms = timed_step();
          const bool returned_gated = gate.closed();
          live = query();
          require(returned_gated && within_real_time_limit(held_present_ms) && live.awaiting == 1 &&
              live.offered_id == before_held.offered_id && live.in_order && live.order == unsigned(order::queue),
            ("A Present waited for a held second-queue layer copy or read it before its fence reached it: returned_gated=" +
              std::to_string(returned_gated) + " elapsed_ms=" +
              std::to_string(held_present_ms) + " awaiting=" + std::to_string(live.awaiting) + " offered=" +
              std::to_string(live.offered_id) + " held=" + std::to_string(window.capture_id)).c_str());
          checked(foreign[0].list->Reset(reset_allocator.p, nullptr), "Reset the held copy's list after its submission");
          checked(foreign[0].list->Close(), "Close the early-reset list");
          require(query().awaiting == 1, "Resetting a submitted list dropped its held layer copy");
          gate.open();
        }
        wait(second.p);
        present_frame();
        live = query();
        held_fence_value = live.fence_value;
        require(!live.awaiting && live.offered_id == before_held.capture_id + 1 && live.in_order &&
            live.order == unsigned(order::fence_passed) && live.fence_value && live.executed_queue &&
            live.executed_queue != live.presenting_queue,
          ("A second-queue layer copy, after a bundle and an early list reset, was not offered in fence order once its "
            "fence reached it: offered=" + std::to_string(live.offered_id) + " order=" + std::to_string(live.order) +
            " awaiting=" + std::to_string(live.awaiting)).c_str());
        // The schedule that froze Stellar Blade (10-06, frame generation): each
        // frame's copy runs on the second queue behind a signal the presenting
        // queue queues after that frame's Present (presented), and the
        // presenting queue's next frame waits for the second queue's previous
        // copy (copied). The CPU queues frame N+1 while frame N may still run.
        // A GPU wait for frame N's copy before Present N closed this into a
        // cycle that only a CPU rescue left (1078 ms live); now Present N reads
        // the copy before it, both Presents run at GPU speed, and each copy is
        // offered once its fence reached it.
        confirm();
        const auto before_cycle = query();
        std::uint64_t cycle_elapsed{};
        {
          cpu_gate presented, copied;
          presented.value = 2;
          make_gate(presented, "Gate after each Present");
          make_gate(copied, "Second queue's copy of the previous frame");
          com_ptr<ID3D12CommandAllocator> spare;
          checked(game->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(spare.put())),
            "Second frame allocator");
          struct restore_allocator {
            com_ptr<ID3D12CommandAllocator> &current, &other;
            bool swapped = false;
            ~restore_allocator() { if (swapped) std::swap(current.p, other.p); }
          } frame_allocator{allocator, spare};
          run_foreign_on(foreign[0], presented.fence.p, 1);
          checked(second->Signal(copied.fence.p, 1), "Signal the second queue's frame-N copy");
          after_present = [&, gate = presented.fence.p] {
            checked(queue->Signal(gate, 1), "Open the second queue's gate after Present N");
          };
          const auto start = clock.wall_now();
          // The helper's one stated exception: an engaged frame boundary
          // follows this deferred Present N while its own work and frame N's
          // second-queue copy may still run (no ring watches them yet; the
          // copy waits for the signal queued after Present N). Present N+1's
          // ring wait (frame_n_watch) and completion wait cover both before
          // the next boundary.
          defer_completion = true;
          present_frame();
          defer_completion = false;
          // Present N ran latest() before its own GPU work, so frame N's copy,
          // gated behind it, was held and the copy before it was offered.
          const auto frame_n = query();
          run_foreign_on(foreign[1], presented.fence.p, 2);
          // C3b (main()): engaged, frame N's copy on the second queue, which
          // only Present N's queued signal gates, completes before Present
          // N+1, as on a GPU ahead of it; otherwise whether Present N+1 offers
          // it is GPU timing (the verdict below allows both).
          const std::uint64_t frame_n_copied = 1;
          const auto frame_n_watch = clock.watch("second_queue_frame_n", &copied.fence.p, &frame_n_copied);
          // Frame N's list may still execute: frame N+1 records with another
          // allocator.
          std::swap(allocator.p, spare.p);
          frame_allocator.swapped = true;
          before_frame = [&, gate = copied.fence.p] {
            checked(queue->Wait(gate, 1), "Frame N+1 waits for the second queue's frame-N copy");
          };
          after_present = [&, gate = presented.fence.p] {
            checked(queue->Signal(gate, 2), "Open the second queue's gate after Present N+1");
          };
          present_frame();
          cycle_elapsed = clock.wall_now() - start;
          before_frame = {};
          after_present = {};
          live = query();
          // A GPU wait for frame N's copy before Present N closes a cycle that
          // no CPU opens before the gates' destructors: Present N+1's own
          // completion wait (3 s, a hang bound) fails it. A cycle the add-on
          // itself rescued from the CPU ends inside that bound; only its real
          // time tells it from GPU speed, so --wall-clock keeps the old limit
          // (within_real_time_limit) and the game clock prints it as a
          // MEASURE line.
          require(within_real_time_limit(cycle_elapsed) && frame_n.awaiting == 1 &&
              frame_n.offered_id == before_cycle.offered_id &&
              frame_n.order == unsigned(order::queue) && frame_n.capture_id == before_cycle.capture_id + 1 &&
              (live.offered_id == before_cycle.offered_id || live.offered_id == frame_n.capture_id) &&
              live.capture_id == frame_n.capture_id + 1,
            ("A frame-generation schedule with second-queue layer copies stalled the presenting queue or offered a copy "
              "before its fence reached it: elapsed_ms=" + std::to_string(cycle_elapsed) + " frame_n_awaiting=" +
              std::to_string(frame_n.awaiting) + " frame_n_offered=" + std::to_string(frame_n.offered_id) +
              " offered=" + std::to_string(live.offered_id) + " captured=" + std::to_string(live.capture_id)).c_str());
          wait(second.p);
        }
        // Both fences reached: the next Present offers frame N+1's copy, in
        // fence order (no queue is ever revoked).
        present_frame();
        live = query();
        require(!live.awaiting && live.offered_id == live.capture_id && live.in_order &&
            live.order == unsigned(order::fence_passed) && live.fence_value > held_fence_value &&
            live.executed_queue != live.presenting_queue,
          "Once their fences reached them, the schedule's second-queue layer copies were not offered in fence order");
        // The game's own fence orders the presenting queue after the second
        // queue's copy (handoff: signalled there after the layer list, waited
        // for before the frame): the next Present reads that copy at once,
        // though it cannot have run yet (its queue is gated until later). A
        // CPU signal of the handoff then breaks the proof: the copy is held
        // for the add-on's fence again, and the one before it stands in. Two
        // frames without a gate settle the handoff in the queue-order model.
        confirm();
        {
          cpu_gate gate;
          make_gate(gate, "Gate of the ordered copy");
          com_ptr<ID3D12Fence> handoff;
          checked(game->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(handoff.put())), "Game handoff fence");
          com_ptr<ID3D12CommandAllocator> spare;
          checked(game->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(spare.put())),
            "Allocator for the frame after the ordered copy's");
          std::uint64_t handed = 0;
          const auto hand_over = [&](foreign_list &l, ID3D12Fence *held_by) {
            run_foreign_on(l, held_by, 1);
            checked(second->Signal(handoff.p, ++handed), "Signal the handoff after the layer list");
            checked(queue->Wait(handoff.p, handed), "Wait for the handoff on the presenting queue");
          };
          for (auto &l : foreign) {
            hand_over(l, nullptr);
            present_frame();
          }
          const auto before = query();
          hand_over(foreign[0], gate.fence.p);
          gate.arm(gate_limit_ms);
          defer_completion = true;
          present_frame();
          const auto ahead = query();
          const bool ahead_gated = gate.closed();
          checked(handoff->Signal(handed - 1), "Signal the handoff from the CPU");
          std::swap(allocator.p, spare.p); // The deferred frame's list has not run.
          present_frame();
          const auto broken = query();
          const bool broken_gated = gate.closed();
          defer_completion = false;
          gate.open();
          wait(queue.p);
          std::swap(allocator.p, spare.p);
          present_frame();
          live = query();
          const auto describe = [](const char *when, const sunshine_game3d::ui_layer::test_live_state &value) {
            return std::string(" ") + when + ": captured=" + std::to_string(value.capture_id) + " offered=" +
              std::to_string(value.offered_id) + " order=" + std::to_string(value.order) + " awaiting=" +
              std::to_string(value.awaiting) + " presents_since_copy=" + std::to_string(value.presents_since_copy);
          };
          require(ahead_gated && ahead.capture_id == before.capture_id + 1 && ahead.offered_id == ahead.capture_id &&
              ahead.order == unsigned(order::ordered) && ahead.in_order && ahead.awaiting && ahead.presents_since_copy == 1 &&
              ahead.executed_queue != ahead.presenting_queue,
            ("A layer copy the game's own fence orders the presenting queue after was not offered in the next Present:" +
              describe("before", before) + describe("ahead", ahead)).c_str());
          require(broken_gated && broken.offered_id == before.capture_id && broken.order == unsigned(order::fence_passed) &&
              broken.awaiting == 1 && live.offered_id == ahead.capture_id && live.order == unsigned(order::fence_passed),
            ("A layer copy whose proof broke was not held for its fence again:" + describe("broken", broken) +
              describe("after", live)).c_str());
        }
        skip_layer = false;
        render_tracked_depth = [&] { real_frame(); draw_layer(); };
        present_frame();
        live = query();
        require(live.in_order && live.order == unsigned(order::queue) && live.executed_queue == live.presenting_queue,
          "The next layer copy run on the presenting queue was not in queue order again");
        evidence << "layer-cross-queue same_queue_held_until_submitted=1 held_until_signal=1 held_until_fence=1 held_present_ms=" << held_present_ms <<
          " early_reset_kept_held=1 fence_passed=1 fg_schedule_ms=" << cycle_elapsed << " ordered_ahead=1 presenting_queue_waits=0\n";
        std::printf("MEASURE layer cross-queue: held_present_ms=%llu fg_schedule_ms=%llu\n",
          static_cast<unsigned long long>(held_present_ms), static_cast<unsigned long long>(cycle_elapsed));
        std::puts("PASS D3D12 layer queue order: a copy run on the presenting queue before its Present is held until its "
          "native submission returned, then in queue order and names that Present; one run on a second direct queue, kept "
          "across a bundle, is held (the previous copy stays "
          "offered) until its fence signal is recorded after the native submission and the CPU sees that fence reach it, "
          "also across an early reset of its list; a Present meanwhile never waits for it; the frame-generation schedule "
          "that closed a cycle with a GPU wait runs at GPU speed and its copies are offered in fence order once reached; "
          "a copy the game's own fence orders the presenting queue after is offered in the next Present though it cannot "
          "have run yet, and held again once a CPU signal breaks that proof; "
          "the next copy on the presenting queue is in queue order again");

        // C12 #17: a D3D12 render pass whose render target begins with a
        // CLEAR to (0, 0, 0, 0) is a layer clear. ReShade reports it before
        // the native BeginRenderPass, so the copy recorded there, outside the
        // pass, holds the previous frame's layer: the layer, no longer
        // cleared any other way, expires, is confirmed again by render-pass
        // clears alone, and its offered copy holds the drawn layer's alpha
        // exactly (a copy recorded after the native call would sit inside the
        // pass, after the clear). A CLEAR to alpha 1 records no copy.
        {
          com_ptr<ID3D12GraphicsCommandList4> pass_list;
          checked(commands->QueryInterface(IID_PPV_ARGS(pass_list.put())), "The game list has no render passes");
          float pass_clear[4]{};
          const auto pass_layer = [&] {
            D3D12_RENDER_PASS_RENDER_TARGET_DESC target{};
            target.cpuDescriptor = layer_rtv;
            target.BeginningAccess.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR;
            target.BeginningAccess.Clear.ClearValue.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            std::memcpy(target.BeginningAccess.Clear.ClearValue.Color, pass_clear, sizeof(pass_clear));
            target.EndingAccess.Type = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE;
            pass_list->BeginRenderPass(1, &target, nullptr, D3D12_RENDER_PASS_FLAG_NONE);
            pass_list->EndRenderPass();
            // The UI drawn after the pass, as draw_layer draws it after its clear.
            transition(commands.p, layer.p, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION from{}, to{};
            from.pResource = layer_upload.p; from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint = layer_footprint;
            to.pResource = layer.p; to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            transition(commands.p, layer.p, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
          };
          // Expire the layer: no clear for longer than max_clear_gap_ms.
          render_tracked_depth = [&] { real_frame(); };
          present_frame();
          clock.hitch(sunshine_game3d::ui_layer::max_clear_gap_ms + 50);
          present_frame();
          const auto expired = query().capture_id;
          render_tracked_depth = [&] { real_frame(); pass_layer(); };
          for (unsigned i = 0; i != sunshine_game3d::ui_layer::confirm_clears; ++i) {
            present_frame();
            require(query().capture_id == expired, "A render-pass clear copied the layer before it was confirmed again");
          }
          present_frame();
          present_frame();
          live = query();
          require(live.capture_id > expired && live.offered_id == live.capture_id && live.offered_copy && live.in_order &&
              live.order == unsigned(order::queue) && live.format == unsigned(DXGI_FORMAT_R8G8B8A8_UNORM),
            ("Render-pass clears alone did not confirm the layer and offer its copy in queue order: captured=" +
              std::to_string(live.capture_id) + " expired=" + std::to_string(expired) + " offered=" +
              std::to_string(live.offered_id) + " format=" + std::to_string(live.format)).c_str());
          // The offered copy holds the previous frame's layer, exactly.
          com_ptr<ID3D12Resource> copy_back;
          auto *copy = reinterpret_cast<ID3D12Resource *>(live.offered_copy);
          const auto copy_desc = copy->GetDesc();
          D3D12_PLACED_SUBRESOURCE_FOOTPRINT back_footprint{};
          UINT64 back_bytes = 0;
          game->GetCopyableFootprints(&copy_desc, 0, 1, 0, &back_footprint, nullptr, nullptr, &back_bytes);
          buffer(copy_back, back_bytes, D3D12_HEAP_TYPE_READBACK);
          begin_commands();
          constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
          transition(commands.p, copy, sampled, D3D12_RESOURCE_STATE_COPY_SOURCE);
          D3D12_TEXTURE_COPY_LOCATION back_from{}, back_to{};
          back_from.pResource = copy; back_from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
          back_to.pResource = copy_back.p; back_to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
          back_to.PlacedFootprint = back_footprint;
          commands->CopyTextureRegion(&back_to, 0, 0, 0, &back_from, nullptr);
          transition(commands.p, copy, D3D12_RESOURCE_STATE_COPY_SOURCE, sampled);
          submit();
          const std::uint8_t *bytes = nullptr;
          checked(copy_back->Map(0, nullptr, reinterpret_cast<void **>(const_cast<std::uint8_t **>(&bytes))), "Map the layer copy");
          std::size_t mismatched = 0;
          for (unsigned y = 0; y != height; ++y)
            for (unsigned x = 0; x != width; ++x)
              mismatched += bytes[back_footprint.Offset + size_t(y) * back_footprint.Footprint.RowPitch + size_t(x) * 4 + 3] !=
                layer_pattern[(size_t(y) * width + x) * 4 + 3];
          const D3D12_RANGE no_write{};
          copy_back->Unmap(0, &no_write);
          require(!mismatched, ("The render-pass layer copy does not hold the previous frame's layer alpha: " +
            std::to_string(mismatched) + " pixels differ").c_str());
          // A CLEAR to alpha 1 is no layer clear: no copy.
          const auto before_opaque = query().capture_id;
          pass_clear[3] = 1.f;
          for (unsigned i = 0; i != 3; ++i) { present_frame(); }
          require(query().capture_id == before_opaque, "A render-pass CLEAR to alpha 1 copied the layer");
          render_tracked_depth = [&] { real_frame(); draw_layer(); };
          for (unsigned i = 0; i != 2; ++i) { present_frame(); }
          evidence << "layer-render-pass confirmed_by_pass_clears=1 copy_before_native_pass=1 opaque_clear_ignored=1\n";
          std::puts("PASS D3D12 layer render-pass clear: a pass beginning with a CLEAR to (0, 0, 0, 0) confirms the layer "
            "on its own and its copy, recorded before the native BeginRenderPass, holds the previous frame's layer alpha "
            "exactly; a CLEAR to alpha 1 records no copy");
        }

        // Dump 3D census copies follow the same queue order (game3d_ui_layer.h,
        // census_verdict): the dump reads one only with CPU proof that its
        // write completed (here: its second-queue fence reached and its list
        // reset), defers for it at most census_wait_ms after arming, never
        // makes the presenting queue wait, and omits a copy without proof.
        // The layer holds layer_pattern (the last frame drew it); the frames
        // below leave it alone, so only the foreign lists clear it.
        {
          using sunshine_game3d::ui_layer::census_wait_ms;
          skip_layer = true;
          render_tracked_depth = [&] {
            real_frame();
            if (!skip_layer) draw_layer();
          };
          const auto responded = [&] {
            return std::uint64_t(InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->response_id), 0, 0)) ==
              box.request;
          };
          // A new request; the next Present's poll arms the census, so the
          // clears after it are its copies.
          const auto request_census = [&] {
            box.request = box.state->request_id + 1;
            InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->request_id), box.request);
            present_frame();
            require(!responded(), "A census dump completed at the Present that armed it");
          };
          // A Dump 3D mailbox, bounded in wall time (the census deadline it
          // may wait for is game time, which an engaged clock plays faster).
          const auto await_census = [&](std::uint64_t limit_ms) {
            for (const auto until = clock.wall_now() + limit_ms; !responded() && clock.wall_now() < until;) { present_frame(); }
            require(responded() && box.state->response.result == dump::status::complete &&
                box.state->response.json_bytes <= dump::max_json_bytes && box.state->response.texture_count <= dump::max_textures,
              "Production Dump3D did not complete a census capture");
            return nlohmann::json::parse(std::string(box.state->json, box.state->response.json_bytes));
          };
          const auto release_census = [&] {
            InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->released_id), box.request);
            present_frame();
          };
          const auto layer_row = [&](const nlohmann::json &metadata) {
            for (const auto &entry : metadata.at("ui_layer_census").at("candidates"))
              if (entry.at("source") == layer_source) return entry;
            throw std::runtime_error("The dump census has no row for the UI layer: " + metadata.at("ui_layer_census").dump());
          };
          const auto artifact = [&](unsigned kind) {
            for (unsigned i = 0; i < box.state->response.texture_count; ++i)
              if (unsigned(box.state->response.textures[i].kind) == kind) return int(i);
            return -1;
          };
          const auto reset_list = [&](foreign_list &l) {
            checked(l.allocator->Reset(), "Reset the census list's allocator");
            checked(l.list->Reset(l.allocator.p, nullptr), "Reset the census list");
            checked(l.list->Close(), "Close the reset census list");
            l.open = false;
          };
          // (a) Gated on the second queue: the dump is not taken (nothing is
          // published) and no Present waits while the copy's fence is below its
          // value; once the fence reached it and its list was reset, the dump
          // reads it in fence order and holds the layer as it was before the
          // foreign clear.
          std::uint64_t gated_ms{};
          nlohmann::json fenced_row;
          {
            cpu_gate gate;
            make_gate(gate, "Census copy gate");
            request_census();
            run_foreign_on(foreign[0], gate.fence.p, 1);
            gate.arm(gate_limit_ms);
            const auto submitted = query();
            require(submitted.census_copies == 1 && submitted.census_awaiting == 1 && submitted.census_pending == 1,
              ("A gated second-queue census copy was not held for its fence: copies=" +
                std::to_string(submitted.census_copies) + " awaiting=" + std::to_string(submitted.census_awaiting) +
                " pending=" + std::to_string(submitted.census_pending)).c_str());
            for (unsigned i = 0; i != 4; ++i) {
              gated_ms = std::max(gated_ms, timed_step());
              require(gate.closed(), ("A Present waited for a gated census copy: its gate opened at the limit first, "
                "slowest_ms=" + std::to_string(gated_ms)).c_str());
              require(!responded(), "The dump read a census copy whose second-queue fence had not reached its value");
            }
            require(within_real_time_limit(gated_ms) && query().census_awaiting == 1,
              ("A Present waited for a gated census copy, or the copy left its fence: slowest_ms=" +
                std::to_string(gated_ms)).c_str());
            gate.open();
          }
          wait(second.p);
          reset_list(foreign[0]);
          {
            const auto metadata = await_census(5000);
            const auto &census = metadata.at("ui_layer_census");
            fenced_row = layer_row(metadata);
            const auto presenting = query().presenting_queue;
            if (!(fenced_row.at("captured") == true && fenced_row.at("status") == "captured_before_clear" &&
                  fenced_row.at("read_order") == "fence_passed" && fenced_row.at("fence_value") > 0 &&
                  fenced_row.at("executed_queue") != 0 && fenced_row.at("executed_queue") != presenting &&
                  fenced_row.at("executed_queue") != sunshine_game3d::ui_layer::mixed_queue &&
                  fenced_row.at("presents_since_copy") >= 1 && census.at("ordering") == "proven" &&
                  census.at("settled") == true && census.at("wait_ms") < census_wait_ms))
              throw std::runtime_error("A second-queue census copy was not read in fence order once its fence reached it: " +
                census.dump());
            const auto index = artifact(fenced_row.at("artifact_id").get<unsigned>());
            require(index >= 0, "The dump omitted a census copy proven by its fence");
            const auto &item = box.state->response.textures[unsigned(index)];
            com_ptr<ID3D12Resource> copied;
            checked(game->OpenSharedHandle(reinterpret_cast<HANDLE>(item.handle), IID_PPV_ARGS(copied.put())),
              "Open the fenced census copy");
            require(read(copied.p, D3D12_RESOURCE_STATE_COMMON) == layer_pattern,
              "The fenced census copy is not the layer as it was before the foreign clear");
            release_census();
          }
          // (b) Gated past census_wait_ms: the dump is taken at the deadline
          // without reading the copy (awaiting_fence, no artifact, settled
          // false) while the gate is still closed, and no Present waits.
          std::uint64_t deadline_ms{};
          {
            constexpr DWORD census_gate_ms = DWORD(census_wait_ms) + 1000;
            cpu_gate gate;
            make_gate(gate, "Census gate past the wait");
            request_census();
            run_foreign_on(foreign[1], gate.fence.p, 1);
            gate.arm(census_gate_ms);
            const auto until = clock.now() + census_gate_ms - 300;
            while (!responded() && clock.now() < until) deadline_ms = std::max(deadline_ms, timed_step());
            require(responded() && gate.fence->GetCompletedValue() < 1,
              "The census dump did not complete at its deadline while the copy's queue was still gated");
            const auto metadata = await_census(0);
            const auto &census = metadata.at("ui_layer_census");
            const auto row = layer_row(metadata);
            if (!(row.at("captured") == false && row.at("status") == "awaiting_fence" && row.at("read_order").is_null() &&
                  row.at("fence_value") > 0 && census.at("settled") == false && census.at("wait_ms") >= census_wait_ms &&
                  artifact(row.at("artifact_id").get<unsigned>()) < 0 && within_real_time_limit(deadline_ms)))
              throw std::runtime_error("A census copy gated past the wait was read, waited for, or not reported awaiting "
                "its fence: slowest_ms=" + std::to_string(deadline_ms) + " " + census.dump());
            release_census();
            gate.open();
          }
          wait(second.p);
          reset_list(foreign[1]);
          // (c) A clear recorded into a list that never executes: omitted at the
          // deadline as not_executed; the list is then reset, never executed,
          // so the retired copy is never written.
          {
            auto &l = foreign[0];
            request_census();
            checked(l.allocator->Reset(), "Reset the unexecuted census list's allocator");
            checked(l.list->Reset(l.allocator.p, nullptr), "Reset the unexecuted census list");
            l.list->ClearRenderTargetView(layer_rtv, transparent, 0, nullptr);
            checked(l.list->Close(), "Close the unexecuted census list");
            const auto metadata = await_census(census_wait_ms + 4000);
            const auto &census = metadata.at("ui_layer_census");
            const auto row = layer_row(metadata);
            if (!(row.at("captured") == false && row.at("status") == "not_executed" && row.at("executed_queue") == 0 &&
                  census.at("settled") == false && census.at("wait_ms") >= census_wait_ms &&
                  artifact(row.at("artifact_id").get<unsigned>()) < 0))
              throw std::runtime_error("A census copy whose list never executed was read or not reported not_executed: " +
                census.dump());
            release_census();
            reset_list(l);
          }
          skip_layer = false;
          render_tracked_depth = [&] { real_frame(); draw_layer(); };
          evidence << "layer-census fence_passed=1 gated_present_ms=" << gated_ms << " fence_value=" <<
            fenced_row.at("fence_value") << " deadline_awaiting_fence=1 deadline_present_ms=" << deadline_ms <<
            " not_executed=1 presenting_queue_waits=0\n";
          std::printf("MEASURE layer census: gated_present_ms=%llu deadline_present_ms=%llu\n",
            static_cast<unsigned long long>(gated_ms), static_cast<unsigned long long>(deadline_ms));
          std::puts("PASS D3D12 layer census order: a census copy run on a second queue is not read while its fence is "
            "below its value (no Present waits), and is read in fence order with the layer's content once its fence "
            "reached it and its list was reset; one still gated at the deadline and one never executed are omitted "
            "(awaiting_fence, not_executed) and the dump completes without them");
        }
      }
      evidence << "public-ui-hook descriptor_type=" << resource_type << " source_format=90 captured_format=87 tag=23 covered=" << covered <<
        " exact_consumed_and_optional=1 post_tag_opaque_overwrite=1 host_ack_immutable=1 offscreen_ui_layer=1 live_ui_layer_mask=1 frame_tags=" << bool(sl.frame_tag) << '\n';
      std::puts("PASS actual public SL tag23 hook: typeless90 to typed87, automatic GPU mask equals pre-overwrite alpha and optional dump exact before opaque overwrite; host lease immutable");
      std::puts("PASS live offscreen UI layer: offered in its own slot beside tag 23 from the first frame; without tag 23 and once accepted, the layer copied before its clear is the automatic UI mask exactly as its raw alpha, tint within twice its alpha included, the UI on the plane and the scene rows beside it off it; straight alpha is V1-invalid; opaque everywhere over a flat presented frame it is full-frame UI (by the layer route 8 before acceptance, by itself after)");
    }

    // Without a viewer only a Present whose status sample is due (one every
    // 100 ms) detects UI, and the others keep its mask; a viewer's first
    // Present detects again.
    void detects_at_the_sample_rate_without_a_viewer() {
      using state = sunshine_game3d::ui_detection_snapshot::run_state;
      const auto module = GetModuleHandleW(L"SunshineSBSTest.addon64");
      const auto last_render = reinterpret_cast<BOOL (*)(api::effect_runtime *, sunshine_game3d::test::last_render *)>(
        GetProcAddress(module, "SunshineGame3DTestLastRender"));
      struct viewed_scope {
        void (*set)(BOOL);
        ~viewed_scope() { if (set) set(TRUE); }
      } viewed{reinterpret_cast<void (*)(BOOL)>(GetProcAddress(module, "SunshineSbsTestSetViewed"))};
      require(last_render && viewed.set, "Test add-on lacks its viewer or last-render control");
      const auto detection = [&] {
        present_frame();
        sunshine_game3d::test::last_render render;
        require(last_render(observed.runtime, &render) && render.sequence, "A Present had no native Game 3D render to observe");
        return state(render.ui_detection);
      };
      require(detection() == state::ran, "A viewed Present did not detect UI");
      viewed.set(FALSE);
      const auto started = clock.now();
      unsigned presents = 0, detections = 0;
      do {
        const auto seen = detection();
        require(seen != state::inactive, "A Present without a viewer lost the UI mask");
        detections += seen == state::ran;
        ++presents;
      } while (clock.now() - started < 1000);
      const auto samples = unsigned((clock.now() - started) / 100);
      require(detections >= 5 && detections <= samples + 1 && detections < presents,
        "Without a viewer UI detection did not run at the rate of its status samples");
      viewed.set(TRUE);
      require(detection() == state::ran, "A viewer's first Present did not detect UI");
      std::printf("PASS UI detection without a viewer: %u of %u Presents detected in %u sample intervals, and the viewer's first one did\n",
        detections, presents, samples);
    }

    void run_automatic_ui_tags(HMODULE sdk) {
      using namespace sunshine_streamline;
      namespace dump = ::game3d_debug;
      const auto tag_call = reinterpret_cast<abi_v2::set_tag>(GetProcAddress(sdk, "slSetTag"));
      const auto new_token = reinterpret_cast<abi_v2::get_new_frame_token>(GetProcAddress(sdk, "slGetNewFrameToken"));
      const auto constants_call = reinterpret_cast<abi_v2::set_constants>(GetProcAddress(sdk, "slSetConstants"));
      const bool failed_off = sunshine_camera_fixture::flag("SUNSHINE_GAME3D_UI_FAILED_OFF_TEST");
      set_options_t options_call{};
      if (failed_off) {
        const auto getter = reinterpret_cast<abi_v2::get_feature_function>(GetProcAddress(sdk, "slGetFeatureFunction"));
        const auto set_result = reinterpret_cast<void (*)(std::int32_t)>(GetProcAddress(sdk, "SunshineFixtureSetOptionsResult"));
        void *function{};
        require(getter && set_result && getter(1000, "slDLSSGSetOptions", function) == 0 && function,
          "Failed-Off regression requires the controllable public SDK options result");
        set_result(1); options_call = reinterpret_cast<set_options_t>(function);
      }
      const auto set_foreground = reinterpret_cast<void (*)(HWND)>(GetProcAddress(
        GetModuleHandleW(L"SunshineSBSTest.addon64"), "SunshineSbsTestSetForeground"));
      require(tag_call && new_token && constants_call && set_foreground && source_format == DXGI_FORMAT_R10G10B10A2_UNORM,
        "Public UI regression requires the real global SL tag entry and native R10 color");
      struct foreground_scope {
        void (*set)(HWND);
        ~foreground_scope() { set(nullptr); }
      } foreground{set_foreground};
      set_foreground(window); // Select the hidden fixture without moving desktop focus.
      const abi_v2::viewport viewport{{nullptr, viewport_guid, 1}, 0};
      com_ptr<ID3D12Resource> hudless, upload;
      auto desc = backbuffers[0]->GetDesc();
      desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      const auto heap = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
      checked(game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(hudless.put())), "Create public HUDless input");
      auto hudless_bytes = source_bytes;
      std::vector<float> expected(size_t(width) * height);
      for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) {
        const auto pixel = size_t(y) * width + x;
        const bool covered = x >= width / 8 && x < width / 4 && y >= height * 3 / 4 && y < height * 7 / 8;
        expected[pixel] = covered ? 1.f : 0.f;
        if (covered) {
          std::uint32_t value{}; std::memcpy(&value, hudless_bytes.data() + pixel * 4, 4);
          value = (value & ~1023u) | ((value & 1023u) - 16u);
          std::memcpy(hudless_bytes.data() + pixel * 4, &value, 4);
        }
      }
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      fill_upload(upload, desc, hudless_bytes.data(), footprint);
      unsigned frame_number{};
      render_tracked_depth = [&] {
        draw(*decoy); permitted_supply(game3d_continuity::generic_boundary); write_depth_pixels();
        auto *list = reinterpret_cast<ID3D12GraphicsCommandList *>(game_native_command);
        abi_v2::frame_token *token{}; const auto frame = ++frame_number;
        require(new_token(token, &frame) == 0 && token, "Public tag regression could not obtain frame token");
        abi_v2::constants constants{}; constants.base = {nullptr, constants_guid, 1};
        constants.common.camera_view_to_clip = camera.projection;
        constants.common.clip_to_camera_view = camera.inverse_projection;
        constants.common.camera_near = camera.near_plane; constants.common.camera_far = camera.far_plane;
        constants.common.camera_fov = camera.fov; constants.common.camera_aspect = camera.aspect;
        constants.common.camera_right[0] = constants.common.camera_up[1] = constants.common.camera_forward[2] = 1;
        constants.depth_inverted = 1;
        require(constants_call(constants, *token, viewport) == 0, "Public standalone constants changed the SDK result");
        transition(list, hudless.p, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION from{}, to{};
        from.pResource = upload.p; from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; from.PlacedFootprint = footprint;
        to.pResource = hudless.p; to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        transition(list, hudless.p, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        // Exact live descriptor pattern: zero Resource header/dimensions and
        // full tagged extents; one global depth/motion/HUDless batch at viewport0.
        abi_v2::resource resources[3]{};
        resources[0].native = selected->resource.p; resources[0].state = unsigned(selected->state);
        resources[1].native = selected->resource.p; resources[1].state = unsigned(selected->state);
        resources[2].native = hudless.p; resources[2].state = D3D12_RESOURCE_STATE_COPY_SOURCE;
        const abi_v2::resource_tag tags[]{
          {{nullptr, tag_guid, 1}, &resources[0], 0, 0, active_area},
          {{nullptr, tag_guid, 1}, &resources[1], 1, 0, active_area},
          {{nullptr, tag_guid, 1}, &resources[2], 2, 0, {0, 0, width, height}}};
        supplied(game3d_continuity::tag_copy);  // The OnlyValidNow depth tag at its call (S1).
        require(tag_call(viewport, tags, 3, list) == 0, "Public mixed UI tags changed the SDK result");
        if (options_call) {
          const fg_options off{{nullptr, fg_options_type, 3}, 0, 0};
          require(options_call(viewport, off) == 1, "Repeated failed Off call changed the SDK result");
        }
      };
      // Only public SDK hooks supply UI/depth. The optional failure case calls
      // unsupported FG Off immediately after each tag, matching the live game.
      // No evaluation or private capture export is used.
      const auto warm_until = clock.now() + 750;
      do { present_frame(); } while (clock.now() < warm_until);
      settle("public-SL-global-tags-no-FG-no-evaluate");
      detects_at_the_sample_rate_without_a_viewer();
      struct mailbox {
        HANDLE handle{}; dump::shared_state_t *state{}; std::uint64_t request{};
        ~mailbox() {
          if (state) {
            if (request) InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&state->released_id), request);
            UnmapViewOfFile(state);
          }
          if (handle) CloseHandle(handle);
        }
      } box;
      const auto name = std::wstring(dump::mapping_prefix) + std::to_wstring(GetCurrentProcessId());
      box.handle = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
      require(box.handle != nullptr, "Public automatic UI test has no production dump mailbox");
      box.state = static_cast<dump::shared_state_t *>(MapViewOfFile(box.handle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(dump::shared_state_t)));
      require(box.state && box.state->signature == dump::magic && box.state->protocol_version == dump::version,
        "Public automatic UI test has incompatible dump mailbox");
      FILETIME created{}, exited{}, kernel{}, user{};
      require(GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user), "Identify UI dump consumer");
      box.state->consumer_pid = GetCurrentProcessId();
      box.state->consumer_creation_time = (std::uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
      box.state->consumer_nonce = 0x55494155544fULL;
      std::uint64_t request_generation{};
      for (unsigned round = 0; round != 2; ++round) {
        for (unsigned i = 0; i != 20; ++i) { present_frame(); }
        box.request = box.state->request_id + 1;
        InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->request_id), box.request);
        const auto until = clock.wall_now() + 10000;
        while (std::uint64_t(InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->response_id), 0, 0)) != box.request && clock.wall_now() < until) {
          present_frame();
        }
        require(box.state->response_id == box.request && box.state->response.result == dump::status::complete &&
            box.state->response.json_bytes <= dump::max_json_bytes && box.state->response.texture_count <= dump::max_textures,
          "Production dump did not finish automatic public UI capture");
        const auto metadata = nlohmann::json::parse(std::string(box.state->json, box.state->response.json_bytes));
        {
          std::ofstream output(runtime_directory / ("public-ui-auto-" + std::to_string(round) + ".json"));
          output << metadata.dump(2) << '\n';
          require(output.good(), "Write public UI regression evidence");
        }
        const auto &replay = metadata.at("replay");
        const auto &attempt = replay.at("source_alpha_capture_attempt");
        const auto &gate = attempt.at("hook_gate");
        require(attempt.at("input_observed") == true && gate.at("state") == "admitted" &&
            gate.at("matching_requests") == 1 && gate.at("seen_kinds") == 8 &&
            attempt.at("request").at("viewport") == 0 && gate.at("viewport") == 0,
          "Actual public UI hook never reached the live request: inspect public-ui-auto JSON gate evidence");
        const auto generation = attempt.at("request_generation").get<std::uint64_t>();
        require(!round || generation == request_generation, "Normal public-hook frames repeatedly replaced the UI request");
        request_generation = generation;
        require(replay.at("source_alpha_ui_fg_mode").at("known") == false &&
            replay.at("source_alpha_ui") == true && replay.at("ui_alpha_source") == "ui_source_color",
          "Automatic public UI detection required FG or bypassed the resolved mask");
        bool paired{};
        for (const auto &candidate : metadata.at("ui_source").at("candidates"))
          if (candidate.at("source") == "sl_hudless_difference")
            paired = candidate.at("available_for_detection") == true && candidate.at("current_present_pair") == true;
        require(paired, "Live public HUDless source did not reach current-frame GPU comparison");
        require(active(inspect()), "Public standalone tags did not retain the actual SL depth and finite native scale");
        bool consumed{}, stereo{};
        for (unsigned i = 0; i != box.state->response.texture_count; ++i) {
          const auto &item = box.state->response.textures[i];
          if (item.kind == dump::artifact::sbs) {
            // An HDR10 game's export is always 10-bit PQ (exports_pq).
            require(item.dxgi_format == DXGI_FORMAT_R10G10B10A2_UNORM && item.width == 2 * width && item.height == height,
              "Public standalone depth dump has wrong SBS format");
            com_ptr<ID3D12Resource> texture;
            checked(game->OpenSharedHandle(reinterpret_cast<HANDLE>(item.handle), IID_PPV_ARGS(texture.put())), "Open standalone public-tag SBS");
            const auto bytes = read(texture.p, D3D12_RESOURCE_STATE_COMMON);
            const auto eye_row = size_t(width) * 4;
            require(bytes.size() == eye_row * 2 * height, "Public standalone SBS has wrong byte count");
            for (unsigned y = 0; y < height; ++y)
              stereo |= std::memcmp(bytes.data() + y * eye_row * 2, bytes.data() + y * eye_row * 2 + eye_row, eye_row) != 0;
            sunshine_parity::write_bytes(runtime_directory / ("public-depth-sbs-" + std::to_string(round) + ".bin"), bytes.data(), bytes.size());
          }
          if (item.kind != dump::artifact::ui_source_color) continue;
          require(item.dxgi_format == DXGI_FORMAT_R32_FLOAT && item.width == width && item.height == height,
            "Automatic public UI dump has wrong resolved-mask format");
          com_ptr<ID3D12Resource> texture;
          checked(game->OpenSharedHandle(reinterpret_cast<HANDLE>(item.handle), IID_PPV_ARGS(texture.put())), "Open resolved automatic UI mask");
          const auto bytes = read(texture.p, D3D12_RESOURCE_STATE_COMMON);
          require(bytes.size() == expected.size() * sizeof(float) && std::memcmp(bytes.data(), expected.data(), bytes.size()) == 0,
            "Automatic public HUDless comparison did not produce exact selective current-frame coverage");
          sunshine_parity::write_bytes(runtime_directory / ("public-ui-mask-" + std::to_string(round) + ".bin"), bytes.data(), bytes.size());
          consumed = true;
        }
        require(consumed && stereo && !v2_capture_calls && !v1_capture_calls,
          "Public tag result lacked the exact mask, distinct stereo eyes, or used private capture injection");
        InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&box.state->released_id), box.request);
      }
      render_tracked_depth = {};
      evidence << "public-ui-auto viewport=0 zero_header=1 omitted_size=1 mixed_tags=0,1,2 FG_unknown=1 repeated_failed_Off=" << failed_off << " SL_evaluate=0 persistent_request="
        << request_generation << " exact_resolved_mask=1 real_SL_depth=1 distinct_eyes=1\n";
      std::puts("PASS actual public mixed SL tags -> persistent UI request -> same-present HUDless comparison -> exact automatic mask, FG unknown and no SL evaluation");
    }

    // The FG cases (run_fg) on the synthetic Streamline SDK's public entry
    // points, which the production hooks observe: one frame script each.
    static constexpr const sunshine_streamline::guid &fg_options_type = sunshine_streamline::fixture_sdk::fg_options_type;
    using fg_options = sunshine_streamline::abi_v2::fg_options_prefix;
    static_assert(sizeof(fg_options) == 40);
    using set_options_t = std::int32_t (*)(const sunshine_streamline::abi_v2::viewport &, const fg_options &);
    struct sl_entry_points {
      sunshine_streamline::abi_v2::get_new_frame_token new_token{};
      sunshine_streamline::abi_v2::set_constants constants{};
      sunshine_streamline::abi_v2::set_tag_for_frame frame_tag{}; // Absent before 2.7: global tags only.
      sunshine_streamline::abi_v2::set_tag global_tag{};
      sunshine_streamline::abi_v2::evaluate_feature evaluate{};
      set_options_t volatile set_options{};
    } sl;
    // Binds sl to the SDK's public entry points (slSetTagForFrame may be
    // absent) and returns its slGetFeatureFunction, which fetches the options.
    sunshine_streamline::abi_v2::get_feature_function bind_streamline(HMODULE sdk) {
      using namespace sunshine_streamline;
      sl.new_token = reinterpret_cast<abi_v2::get_new_frame_token>(GetProcAddress(sdk, "slGetNewFrameToken"));
      sl.constants = reinterpret_cast<abi_v2::set_constants>(GetProcAddress(sdk, "slSetConstants"));
      sl.frame_tag = reinterpret_cast<abi_v2::set_tag_for_frame>(GetProcAddress(sdk, "slSetTagForFrame"));
      sl.global_tag = reinterpret_cast<abi_v2::set_tag>(GetProcAddress(sdk, "slSetTag"));
      sl.evaluate = reinterpret_cast<abi_v2::evaluate_feature>(GetProcAddress(sdk, "slEvaluateFeature"));
      return reinterpret_cast<abi_v2::get_feature_function>(GetProcAddress(sdk, "slGetFeatureFunction"));
    }
    void (*set_foreground)(HWND){};
    const sunshine_streamline::abi_v2::viewport fg_viewport{{nullptr, sunshine_streamline::viewport_guid, 1}, 0};
    // The newest FG frame's explicit index and token, and when its depth tag
    // call began and returned.
    unsigned fg_frame{};
    sunshine_streamline::abi_v2::frame_token *last_token{};
    std::uint64_t tag_started{}, tag_returned{};
    // When an FG frame last supplied an FG copy, its tag's or DLSS-G's (0
    // never): a silent scope's frames hold that copy over their SR copies
    // while it is younger than the source age (frame_generation_holds,
    // fg_held_sr).
    std::uint64_t fg_copy_tick{};
    // A silent FG frame's SR copy, kept off-screen by the scope's hold of its
    // last FG copy (the owner's frame_generation_holds rule): owned and held
    // by FG (supply::owned, supply::fg_held), as the session timelines' held
    // frames are, so the lineage judge (10-28) never asks for it while FG is
    // on. Within the slack of the hold's end the add-on may hold it still.
    void fg_held_sr() {
      if (fg_copy_tick && clock.now() - fg_copy_tick < sunshine_freshness::source_age_ms + game3d_continuity::tag_slack_ms) {
        continuity_log.pending.owned |= game3d_continuity::sr_evaluate;
        continuity_log.pending.fg_held |= game3d_continuity::sr_evaluate;
      }
    }

    void configure_fg(bool enabled) {
      const fg_options value{{nullptr, fg_options_type, 3}, enabled ? 1u : 0u, enabled ? 1u : 0u};
      require(sl.set_options(fg_viewport, value) == 0, "Observed FG options changed the public SDK return value");
    }
    sunshine_streamline::abi_v2::constants camera_constants(bool reset) const {
      sunshine_streamline::abi_v2::constants constants{}; constants.base = {nullptr, sunshine_streamline::constants_guid, 1};
      constants.common.camera_view_to_clip = camera.projection;
      constants.common.clip_to_camera_view = camera.inverse_projection;
      constants.common.camera_near = camera.near_plane; constants.common.camera_far = camera.far_plane;
      constants.common.camera_fov = camera.fov; constants.common.camera_aspect = camera.aspect;
      constants.common.camera_right[0] = constants.common.camera_up[1] = constants.common.camera_forward[2] = 1;
      constants.depth_inverted = 1;
      constants.reset = reset ? 1u : 0u;
      return constants;
    }
    // A tagged texture's sl::ResourceType: eUnknown (8) where the release's
    // header declares it, from 2.7.2 (the contract matrix's S12). The
    // interposers with frame tags (2.7.30 and later) declare it; the 2.6.10
    // one, which has none, is not known to, so it gets eTex2d (0).
    std::uint8_t texture_type() const { return sl.frame_tag ? 8 : 0; }
    // The tagged depth as every FG frame describes it: the selected R32 UAV.
    sunshine_streamline::abi_v2::resource depth_resource() const {
      sunshine_streamline::abi_v2::resource resource{}; resource.base = {nullptr, sunshine_streamline::resource_guid, 1};
      resource.type = texture_type(); resource.native = selected->resource.p; resource.state = unsigned(selected->state);
      resource.width = selected->width; resource.height = selected->height;
      resource.native_format = DXGI_FORMAT_R32_FLOAT; resource.mip_levels = resource.array_layers = 1;
      return resource;
    }
    // Each FG frame begins as the game's: the decoy and the tracked depth
    // drawn, then the frame's own explicit token (message: its case's).
    sunshine_streamline::abi_v2::frame_token &begin_fg_frame(const char *message) {
      draw(*decoy); permitted_supply(game3d_continuity::generic_boundary); write_depth_pixels();
      sunshine_streamline::abi_v2::frame_token *token{}; const auto frame = ++fg_frame;
      require(sl.new_token(token, &frame) == 0 && token, message);
      last_token = token;
      return *token;
    }
    // A real FG frame: constants, an OnlyValidNow depth tag on the game's list
    // (a frame tag where the SDK has one), and its same-frame SR evaluation.
    void real_fg_frame() {
      using namespace sunshine_streamline;
      auto &token = begin_fg_frame("FG SDK did not supply an explicit frame token");
      const auto constants = camera_constants(false);
      require(sl.constants(constants, token, fg_viewport) == 0, "FG constants observation changed the SDK result");
      const auto resource = depth_resource();
      const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 0, 0, active_area};
      // FG is on wherever a script uses this frame: its tag call copies (S1).
      supplied(game3d_continuity::tag_copy);
      fg_copy_tick = tag_started = clock.now();
      const auto tagged = sl.frame_tag ? sl.frame_tag(token, fg_viewport, &tag, 1, reinterpret_cast<void *>(game_native_command)) :
        sl.global_tag(fg_viewport, &tag, 1, reinterpret_cast<void *>(game_native_command));
      require(tagged == 0,
        "FG tag observation changed the SDK result");
      tag_returned = clock.now();
      const base_structure *inputs[]{&fg_viewport.base};
      require(sl.evaluate(0, token, inputs, 1, reinterpret_cast<void *>(game_native_command)) == 0,
        "FG same-frame SR observation changed the SDK result");
    }
    // An FG frame whose ValidUntilPresent depth tag has no command list.
    void commandless_fg_frame() {
      using namespace sunshine_streamline;
      auto &token = begin_fg_frame("Command-less FG SDK did not supply a frame token");
      require(sl.constants(camera_constants(false), token, fg_viewport) == 0, "Command-less FG constants changed the SDK result");
      const auto resource = depth_resource();
      const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 0, 1, active_area};
      supplied(game3d_continuity::tag_copy);  // Copied before its frame's Present (R2).
      fg_copy_tick = clock.now();
      require(sl.global_tag(fg_viewport, &tag, 1, nullptr) == 0, "Command-less FG tag changed the SDK result");
    }
    // An FG frame whose longer-lived depth tag (lifecycle 1 or 2) declares
    // NON_PIXEL_SHADER_RESOURCE, its state at the tag's later use, while the
    // tag call's own list records PIXEL_SHADER_RESOURCE there; or (write)
    // whose list records UNORDERED_ACCESS, a write state, there, which it
    // also declares for the later use.
    void recorded_state_fg_frame(std::uint32_t lifecycle, bool write = false) {
      using namespace sunshine_streamline;
      auto &token = begin_fg_frame("Recorded-state FG SDK did not supply a frame token");
      require(sl.constants(camera_constants(false), token, fg_viewport) == 0, "Recorded-state FG constants changed the SDK result");
      auto *list = reinterpret_cast<ID3D12GraphicsCommandList *>(game_native_command);
      transition(list, selected->resource.p, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      if (write) transition(list, selected->resource.p, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      auto resource = depth_resource();
      resource.state = write ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 0, lifecycle, active_area};
      const auto command = reinterpret_cast<void *>(game_native_command);
      supplied(game3d_continuity::tag_copy);  // At its call from the recorded state, or before its Present (S11).
      fg_copy_tick = clock.now();
      require((sl.frame_tag ? sl.frame_tag(token, fg_viewport, &tag, 1, command) : sl.global_tag(fg_viewport, &tag, 1, command)) == 0,
        "Recorded-state FG tag changed the SDK result");
      if (!write) transition(list, selected->resource.p, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    // The same viewport's SR evaluation with its own depth input.
    void sr_evaluate(const sunshine_streamline::abi_v2::frame_token &token) {
      using namespace sunshine_streamline;
      const auto resource = depth_resource();
      const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 0, 1, active_area};
      const base_structure *inputs[]{&fg_viewport.base, &tag.base};
      supplied(game3d_continuity::sr_evaluate);
      require(sl.evaluate(0, token, inputs, 2, reinterpret_cast<void *>(game_native_command)) == 0,
        "SR evaluation with its own depth changed the SDK result");
    }
    // Assassin's Creed Shadows with FG on (10-22): an SR evaluation (sr), then
    // either an accepted FG tag on the game's list (fg_commands) or a refused
    // command-less one followed by its untag.
    void fallback_frame(bool fg_commands, bool sr) {
      using namespace sunshine_streamline;
      auto &token = begin_fg_frame("FG fallback SDK did not supply a frame token");
      require(sl.constants(camera_constants(false), token, fg_viewport) == 0, "FG fallback constants changed the SDK result");
      if (sr) sr_evaluate(token);
      if (sr && !fg_commands) fg_held_sr();
      const auto resource = depth_resource();
      const auto command = reinterpret_cast<void *>(game_native_command);
      if (fg_commands) {
        const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 0, 0, active_area};
        supplied(game3d_continuity::tag_copy);
        fg_copy_tick = clock.now();
        require((sl.frame_tag ? sl.frame_tag(token, fg_viewport, &tag, 1, command) : sl.global_tag(fg_viewport, &tag, 1, command)) == 0,
          "Accepted FG tag changed the SDK result");
        return;
      }
      const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 0, 1, active_area};
      const abi_v2::resource_tag untag{{nullptr, tag_guid, 1}, nullptr, 0, 0, {}};
      require(sl.global_tag(fg_viewport, &tag, 1, nullptr) == 0 && sl.global_tag(fg_viewport, &untag, 1, command) == 0,
        "Refused FG tag or its untag changed the SDK result");
    }

    // An FG gap after its cache was invalidated: no depth and no identity.
    void missing_fg(const char *label) {
      present_frame(); const auto value = inspect(); log_status(label, value);
      require(!value.ready() && !value.source.ready && !value.source.reused_depth &&
        !value.source.current.capture && !value.source.current.sequence,
        "Invalidated native FG cache supplied previous depth without a fresh successful copy");
    }
    // An FG gap that holds seed's admitted real depth and scale unchanged.
    status held_fg(const status &seed, const char *label) {
      present_frame(); const auto value = inspect();
      require(active(value) && value.source.reused_depth &&
        value.source.current.capture == seed.source.current.capture &&
        value.source.current.sequence == seed.source.current.sequence &&
        value.source.current.resource == seed.source.current.resource && same_scale(value.scale, seed.scale),
        "Native FG hold changed the admitted real depth identity or scale");
      if (label) log_status(label, value);
      return value;
    }
    status recovered_fresh(const status &before, const char *label) {
      render_tracked_depth = [this] { real_fg_frame(); };
      const auto value = settle(label);
      require(!value.source.reused_depth && value.source.current.capture != before.source.current.capture &&
        value.source.current.sequence > before.source.current.sequence,
        "Native FG cache recovered without a newly completed real capture");
      return value;
    }
    // Presents until twelve consecutive Presents have fresh depth from the FG
    // input (frame_generation_input) or from the viewport's SR evaluation.
    void settle_route(const char *label, bool frame_generation_input) {
      const auto until = clock.now() + 15000;
      unsigned consecutive{};
      status s;
      do {
        present_frame(); s = inspect();
        consecutive = active(s) && !s.source.reused_depth && s.source.frame_generation_input == frame_generation_input ?
          consecutive + 1 : 0;
      } while (consecutive < 12 && clock.now() < until);
      log_status(label, s);
      require(consecutive >= 12, frame_generation_input ? "An accepted FG copy did not take its viewport's depth back" :
        "A silent FG scope did not let the same viewport's SR depth through");
      using sunshine_game3d::source_slot;
      const auto rung = frame_generation_input ? source_slot::fg_depth : source_slot::scene_depth;
      require_record(label, rung, rung, sunshine_game3d::source_state::ready, "fresh_copy");
      // SR depth gets through only while the scope is silent, as logged.
      if (!frame_generation_input)
        require_record(label, rung, source_slot::fg_depth, sunshine_game3d::source_state::refused, "FG_scope_silent");
    }
    std::size_t readiness_losses() {
      return reshade_log_count({"Sunshine depth readiness: lost"}) +
        reshade_log_count({"Sunshine depth readiness:", "explicit_reuse_invalidation"});
    }
    // Eight rounds of a real Present of a silent FG scope (fresh SR depth)
    // and its generated Presents, each holding the real frame's SR copy.
    void silent_cadence(const char *label, unsigned generated_frames) {
      for (unsigned round = 0; round < 8; ++round) {
        render_tracked_depth = [this] { fallback_frame(false, true); };
        present_frame(); const auto real = inspect();
        require(active(real) && !real.source.reused_depth && !real.source.frame_generation_input,
          "A real Present of a silent FG scope lost its fresh SR depth");
        render_tracked_depth = {};
        for (unsigned generated = 0; generated < generated_frames; ++generated) {
          present_frame(); const auto value = inspect();
          if (!round && !generated) log_status(label, value);
          require(active(value) && value.source.reused_depth && !value.source.frame_generation_input &&
            value.source.current.capture == real.source.current.capture &&
            value.source.current.sequence == real.source.current.sequence && same_scale(value.scale, real.scale),
            "A generated Present of a silent FG scope did not hold its real frame's SR depth");
        }
      }
    }

    void run_fg(HMODULE sdk) {
      using namespace sunshine_streamline;
      set_foreground = reinterpret_cast<void (*)(HWND)>(GetProcAddress(
        GetModuleHandleW(L"SunshineSBSTest.addon64"), "SunshineSbsTestSetForeground"));
      require(set_foreground, "FG reuse fixture needs the existing controlled foreground observer");
      struct foreground_scope {
        void (*set)(HWND);
        ~foreground_scope() { set(nullptr); }
      } foreground{set_foreground};
      // The export stop at a focus loss ends FG reuse once. This selects our
      // real hidden game HWND in the test observer without moving UI focus.
      set_foreground(window);
      const auto getter = bind_streamline(sdk);
      require(getter && sl.new_token && sl.constants && sl.global_tag && sl.evaluate, "FG metadata fixture lacks public SL exports");
      std::printf("MEASURE SL SDK capability frame_tags=%u; using %s tags\n", unsigned(sl.frame_tag != nullptr), sl.frame_tag ? "frame" : "global");
      void *function{};
      require(getter(1000, "slDLSSGSetOptions", function) == 0 && function, "Public SDK did not expose FG options");
      sl.set_options = reinterpret_cast<set_options_t>(function);
      for (unsigned frame = 0; frame < 4; ++frame) step();
      // This metadata-only SDK exposes the FG tag boundary. Keep its already
      // validated FG nomination path for crop tests; direct SL coverage above
      // separately exercises successful/failed evaluation while FG is off.
      configure_fg(true);
      fg_crop_pairs_and_off();
      fg_cache();
      // eUnknown only where the release declares it (texture_type).
      for (const std::uint32_t type : {0u, 8u})
        if (!type || texture_type())
          run_script({type ? "public-ui-hook-type-8" : "public-ui-hook-type-0", 150000, {}, [&, type] { run_ui_hook(type); }, {}});
      fg_until_present_clear();
      fg_untag();
      fg_commandless_deferred();
      fg_tag_call_recorded_state();
      fg_silent_scope();
      fg_dlssg_evaluation();
      fg_silent_scope_without_api_source();
      fg_linear_rr();
      sl_refused_evaluation();
      fg_other_queue();
      // Below 4K only: the handover across resets does not depend on the
      // extent, and the 4K FG run (fg4k) is already about 133 s. The sub-4K
      // FG runs that include it took 116 to 139 s before its double-reset
      // steps (fx-full-p3 to INT4, 11-01), a few seconds more since.
      if (width < 3840) fg_runtime_reset();
    }

    // The capture lock under game-thread recording (--recorder-threads N, the
    // PD design's section 8; not a verdict). The fixture's other runs record,
    // submit and present on one thread, so the capture lock is never
    // contended there by construction. Here the main thread presents FG
    // frames (real_fg_frame: SL camera, FG tags, DLSS-G's evaluation) while
    // threads threads each record lists_per_frame lists per Present on the
    // presenting queue, as a game's render threads do: Reset, depth
    // barriers, a depth copy, Close and ExecuteCommandLists, the native
    // entry points the capture owner observes on game threads. The add-on's
    // counters (SunshineDepthTestCaptureLockStats) are reset when the threads
    // run and read after seconds; MEASURE lines report them. The counter's
    // own invariants are checked at rest, on any machine (11-01, F91: no
    // test read the numbers the owner's split decision reads): the
    // recorders' acquisitions count in the game role and the Presents' in
    // the present role, every role's histogram holds its waits, each wait has
    // one holder site, and with Diagnostics every present-thread hold is
    // timed. With copy_out (--copy-out) the main thread's depth is SR depth
    // evaluated on another queue's ring of lists, as fg_other_queue's game
    // queue, which the presenting queue waits for: the presenting queue
    // reads it, so each frame's submission on the other queue makes a
    // copy-out in the submission hook (in live E33 logs the largest holder
    // of the long waits, 11-25).
    void run_contention(HMODULE sdk, unsigned threads, unsigned seconds, bool copy_out) {
      using namespace sunshine_streamline;
      using stats_t = BOOL (*)(depth_capture::lock_stats::values *, BOOL);
      const auto stats = reinterpret_cast<stats_t>(GetProcAddress(GetModuleHandleW(L"SunshineSBSTest.addon64"),
        "SunshineDepthTestCaptureLockStats"));
      require(stats, "The test add-on does not export its capture lock counters");
      const auto getter = bind_streamline(sdk);
      require(getter && sl.new_token && sl.constants && sl.global_tag && sl.evaluate, "FG metadata fixture lacks public SL exports");
      void *function{};
      require(getter(1000, "slDLSSGSetOptions", function) == 0 && function, "Public SDK did not expose FG options");
      sl.set_options = reinterpret_cast<set_options_t>(function);
      for (unsigned frame = 0; frame < 4; ++frame) step();
      queue_ring<16> producer_ring;
      if (copy_out) {
        producer_ring.create(game.p, D3D12_COMMAND_LIST_TYPE_DIRECT);
        configure_fg(false);
        active_area = {0, 0, selected->width, selected->height};
        render_tracked_depth = [this] {
          auto &token = begin_fg_frame("Present-queue SR did not supply a frame token");
          require(sl.constants(camera_constants(false), token, fg_viewport) == 0, "SR constants changed the SDK result");
          sr_evaluate(token);
        };
        settle("contention-presenting-queue");
        render_tracked_depth = [this, &producer_ring] {
          abi_v2::frame_token *token{}; const auto frame = ++fg_frame;
          require(sl.new_token(token, &frame) == 0 && token, "Other-queue SR did not supply a frame token");
          last_token = token;
          require(sl.constants(camera_constants(false), *token, fg_viewport) == 0, "Other-queue SR constants changed the SDK result");
          std::uint64_t native{};
          const auto n = producer_ring.open_next(native);
          write_depth_pixels(true, producer_ring.lists[n].p);
          const auto resource = depth_resource();
          const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 0, 1, active_area};
          const base_structure *inputs[]{&fg_viewport.base, &tag.base};
          supplied_elsewhere(game3d_continuity::sr_evaluate);
          require(sl.evaluate(0, *token, inputs, 2, reinterpret_cast<void *>(native)) == 0,
            "Other-queue SR evaluation changed the SDK result");
          producer_ring.execute(n, queue.p);
          completes(game3d_continuity::sr_evaluate, producer_ring.completion());
        };
        settle("contention-copy-out");
      } else {
        configure_fg(true);
        render_tracked_depth = [this] { real_fg_frame(); };
        settle("contention-FG");
      }
      constexpr unsigned lists_per_frame = 4;
      std::mutex pace_mutex;
      std::condition_variable pace;
      std::uint64_t frames{};
      bool stop{};
      std::atomic<std::uint64_t> lists{};
      std::atomic<unsigned> failed{};
      const auto recorder = [&](unsigned index) {
        try {
          com_ptr<ID3D12CommandAllocator> allocator;
          com_ptr<ID3D12GraphicsCommandList> list;
          com_ptr<ID3D12Fence> fence;
          checked(game->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocator.put())), "Create a recorder's allocator");
          checked(game->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.p, nullptr, IID_PPV_ARGS(list.put())), "Create a recorder's list");
          checked(list->Close(), "Close a recorder's initial list");
          checked(game->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.put())), "Create a recorder's fence");
          D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
          D3D12_RESOURCE_DESC desc{};
          desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
          desc.Width = 1280; desc.Height = 720; desc.DepthOrArraySize = 1; desc.MipLevels = 1;
          desc.Format = DXGI_FORMAT_D32_FLOAT; desc.SampleDesc.Count = 1;
          desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
          const D3D12_CLEAR_VALUE clear{DXGI_FORMAT_D32_FLOAT, {1.f}};
          com_ptr<ID3D12Resource> depth, copy;
          checked(game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
            IID_PPV_ARGS(depth.put())), "Create a recorder's depth");
          checked(game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, &clear,
            IID_PPV_ARGS(copy.put())), "Create a recorder's copy");
          std::uint64_t value{}, seen{};
          for (;;) {
            {
              std::unique_lock lock(pace_mutex);
              pace.wait(lock, [&] { return stop || frames != seen; });
              if (stop) break;
              seen = frames;
            }
            for (unsigned n = 0; n != lists_per_frame; ++n) {
              checked(fence->SetEventOnCompletion(value, nullptr), "Wait for a recorder's list");
              checked(allocator->Reset(), "Reset a recorder's allocator");
              checked(list->Reset(allocator.p, nullptr), "Reset a recorder's list");
              transition(list.p, depth.p, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_DEPTH_READ);
              transition(list.p, depth.p, D3D12_RESOURCE_STATE_DEPTH_READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
              list->CopyResource(copy.p, depth.p);
              transition(list.p, depth.p, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
              checked(list->Close(), "Close a recorder's list");
              ID3D12CommandList *submitted[]{list.p};
              queue->ExecuteCommandLists(1, submitted);
              checked(queue->Signal(fence.p, ++value), "Signal a recorder's list");
              lists.fetch_add(1, std::memory_order_relaxed);
            }
          }
          checked(fence->SetEventOnCompletion(value, nullptr), "Wait for a recorder's last list");
        } catch (const std::exception &error) {
          std::fprintf(stderr, "recorder %u: %s" "\n", index, error.what());
          failed.fetch_add(1, std::memory_order_relaxed);
        }
      };
      std::vector<std::thread> workers;
      // The recorders stop and are joined however this run ends.
      struct join_workers {
        std::vector<std::thread> &workers;
        std::mutex &pace_mutex;
        std::condition_variable &pace;
        bool &stop;
        ~join_workers() {
          { std::lock_guard lock(pace_mutex); stop = true; }
          pace.notify_all();
          for (auto &worker : workers) if (worker.joinable()) worker.join();
        }
      } joined{workers, pace_mutex, pace, stop};
      for (unsigned i = 0; i != threads; ++i) workers.emplace_back(recorder, i);
      // The recorders' first lists create their recordings first.
      for (unsigned frame = 0; frame < 8; ++frame) {
        present_frame();
        { std::lock_guard lock(pace_mutex); ++frames; }
        pace.notify_all();
      }
      stats(nullptr, TRUE);
      const auto lists_before = lists.load(std::memory_order_relaxed);
      // Real time: the contention mode never engages the game clock.
      const auto start = clock.wall_now();
      unsigned presents{};
      while (clock.wall_now() - start < std::uint64_t(seconds) * 1000) {
        present_frame();
        ++presents;
        { std::lock_guard lock(pace_mutex); ++frames; }
        pace.notify_all();
      }
      depth_capture::lock_stats::values values;
      stats(&values, FALSE);
      const auto elapsed = clock.wall_now() - start;
      const auto recorded = lists.load(std::memory_order_relaxed) - lists_before;
      if (copy_out) {
        // The other queue's newest copy was copied out at its submission.
        using newest_t = BOOL (*)(std::uint64_t *, BOOL *);
        using reads_t = BOOL (*)(std::uint64_t, BOOL *);
        const auto module = GetModuleHandleW(L"SunshineSBSTest.addon64");
        const auto newest = reinterpret_cast<newest_t>(GetProcAddress(module, "SunshineStreamlineTestNewestCopy"));
        const auto reads = reinterpret_cast<reads_t>(GetProcAddress(module, "SunshineStreamlineTestCaptureReadsCopyOut"));
        std::uint64_t id{};
        BOOL frame_generation{}, copied{};
        require(newest && reads && newest(&id, &frame_generation) && reads(id, &copied) && copied,
          "The other queue's newest copy was not copied out");
      }
      { std::lock_guard lock(pace_mutex); stop = true; }
      pace.notify_all();
      for (auto &worker : workers) worker.join();
      render_tracked_depth = {};
      // Its recordings retire once their work completed, as a game's do.
      if (copy_out) producer_ring.drain();
      require(!failed.load(), "A recorder thread failed");
      report_capture_lock("contention", values, elapsed, presents, threads, recorded);
      // At rest: the recorders are joined; two equal reads 5 ms apart show no
      // count of another thread in flight.
      namespace lock_stats = depth_capture::lock_stats;
      lock_stats::values rest, again;
      for (unsigned attempt = 0; attempt != 20; ++attempt) {
        stats(&rest, FALSE);
        Sleep(5);
        stats(&again, FALSE);
        if (!std::memcmp(&rest, &again, sizeof(rest))) break;
      }
      const auto consistent = [](const lock_stats::role_values &role) {
        std::uint64_t all = 0, long_ones = 0;
        for (std::size_t i = 0; i != lock_stats::buckets; ++i) {
          all += role.histogram[i];
          if (i >= lock_stats::bucket_of(lock_stats::long_wait_ns)) long_ones += role.histogram[i];
        }
        return role.waits <= role.locks && all == role.waits && long_ones == role.long_waits;
      };
      std::uint64_t attributed = 0;
      for (const auto &holder : rest.holders) attributed += holder.waits;
      require(rest.game.locks > 0, "The recorder threads' acquisitions of the capture lock were not counted in the game role");
      require(rest.present.locks >= presents, "The Presents' acquisitions of the capture lock were not counted in the present role");
      require(consistent(rest.game) && consistent(rest.present) && consistent(rest.present_hold),
        "A capture lock role's histogram does not hold its waits");
      require(attributed == rest.game.waits + rest.present.waits, "A capture lock wait was not attributed to one holder site");
      require(rest.present_hold.locks == (diagnostics_off() ? 0 : rest.present.locks),
        "The present thread's holds were not timed exactly while Diagnostics was on");
      std::printf("MEASURE capture lock contention invariants: game_locks=%llu present_locks=%llu waits=%llu attributed=%llu "
        "present_holds=%llu" "\n", static_cast<unsigned long long>(rest.game.locks), static_cast<unsigned long long>(rest.present.locks),
        static_cast<unsigned long long>(rest.game.waits + rest.present.waits), static_cast<unsigned long long>(attributed),
        static_cast<unsigned long long>(rest.present_hold.locks));
    }

    // Public SDK crops, real/generated pairs, dynamic resolution and FG off.
    void fg_crop_pairs_and_off() {
      run_script({"sdk-crops", 45000,
        [&] {
          render_tracked_depth = [this] { real_fg_frame(); };
          settle("SLFG-SDK-full-allocation");
        },
        [&] {
          // These are public SDK extents, not injected shader coordinates. Native
          // rendering must accept the same crop even though no FX uniform exists.
          active_area = {0, 0, selected->width, selected->height-3};
          settle("SLFG-SDK-padded-three-rows");
          active_area = {8, 16, selected->width-32, selected->height-16};
          settle("SLFG-SDK-nonzero-offset-crop");
          std::puts("PASS native SL camera depth accepts padded and nonzero-offset active rectangles with zero installed FX");
        }, {}});
      run_script({"generated-pairs", 30000,
        [&] {
          active_area = {0, 0, selected->width, selected->height-3};
          settle("SLFG-padded-real-depth");
        },
        [&] {
          for (unsigned pair = 0; pair < 8; ++pair) {
            const auto pair_start = clock.wall_now();
            render_tracked_depth = [this] { real_fg_frame(); };
            present_frame(); const auto real = inspect();
            log_status("SLFG-pair-real-depth", real);
            require(active(real) && !real.source.reused_depth, "Fresh FG source did not produce current native depth");
            require_record("SLFG-pair-real-depth", sunshine_game3d::source_slot::fg_depth, sunshine_game3d::source_slot::fg_depth,
              sunshine_game3d::source_state::ready, "fresh_copy");
            require_record("SLFG-pair-real-depth", sunshine_game3d::source_slot::fg_depth,
              sunshine_game3d::source_slot::scene_depth, sunshine_game3d::source_state::inactive, "FG_scope_required");
            // One generated presentation has current color but no new provider call
            // or game depth draw. Observe production retention without modifying it.
            render_tracked_depth = {};
            present_frame(); const auto generated = inspect();
            log_status("SLFG-generated-previous-depth", generated);
            std::printf("MEASURE native FG pair=%u elapsed_ms=%llu real_resource=0x%llx generated_resource=0x%llx expected_resource=0x%llx\n",
              pair, static_cast<unsigned long long>(clock.wall_now()-pair_start),
              static_cast<unsigned long long>(real.source.current.resource),
              static_cast<unsigned long long>(generated.source.current.resource),
              static_cast<unsigned long long>(native(*selected)));
            require(active(generated) && generated.source.reused_depth &&
              generated.source.current.capture == real.source.current.capture &&
              generated.source.current.sequence == real.source.current.sequence && same_scale(generated.scale, real.scale),
              "Generated presentation failed to retain completed real depth and its native matrix scale");
            require_record("SLFG-generated-previous-depth", sunshine_game3d::source_slot::fg_depth,
              sunshine_game3d::source_slot::fg_depth, sunshine_game3d::source_state::held, "retained_copy");
          }
          require_records_match_log("SLFG-pairs");
        }, {}});
      // FG On and a hitch of the source age and more (the 10-27 review's F1,
      // open item 1), between a real frame's calls and its Present, then
      // between a real Present and its generated one: the generated Present
      // holds the real frame's own copy (frame_presenting: a frame with an FG
      // call presents at its declared generated Presents too) at the full
      // stereo strength the real Present had, and the next real Present keeps
      // it. Until the 10-27 review that generated Present was mono
      // (retained_depth_expired, strength 0), and after the second hitch the
      // next real Present restarted the fade from flat.
      run_script({"generated-pairs-hitch", 30000,
        [&] {
          active_area = {0, 0, selected->width, selected->height-3};
          render_tracked_depth = [this] { real_fg_frame(); };
          settle("SLFG-hitch-real-depth");
        },
        [&] {
          using last_render_t = BOOL (*)(api::effect_runtime *, sunshine_game3d::test::last_render *);
          const auto last_render = reinterpret_cast<last_render_t>(GetProcAddress(GetModuleHandleW(L"SunshineSBSTest.addon64"), "SunshineGame3DTestLastRender"));
          require(last_render, "Test add-on lacks its last-render query");
          const auto blend = [&] {
            sunshine_game3d::test::last_render render;
            require(last_render(observed.runtime, &render) && render.sequence, "A Present had no native Game 3D render to observe");
            return render.rendered ? render.parameters.strength_blend : -1.f;
          };
          // Pairs until both Presents of a pair render at full strength.
          float settled = 0.f;
          for (unsigned pair = 0; pair < 60 && settled != 1.f; ++pair) {
            render_tracked_depth = [this] { real_fg_frame(); };
            present_frame();
            const auto real = blend();
            render_tracked_depth = {};
            present_frame();
            settled = real == 1.f && blend() == 1.f ? 1.f : 0.f;
          }
          require(settled == 1.f, "FG pairs did not reach full stereo strength before the hitch cases");
          const DWORD stall = DWORD(sunshine_freshness::source_age_ms + 150);
          for (const bool after_real : {false, true}) {
            const char *phase = after_real ? "SLFG-hitch-after-real-present" : "SLFG-hitch-before-real-present";
            render_tracked_depth = [this, after_real, stall] {
              real_fg_frame();
              if (!after_real) {
                clock.hitch(stall);
              }
            };
            const auto started = clock.now();
            present_frame();
            const auto real = inspect();
            const auto real_blend = blend();
            render_tracked_depth = {};
            if (after_real) {
              clock.hitch(stall);
            }
            // A generated Present of the real Present's frame, after it
            // (judge::present, between).
            continuity_log.generated = continuity_log.between = true;
            present_frame();
            continuity_log.generated = continuity_log.between = false;
            const auto generated = inspect();
            const auto generated_blend = blend();
            const auto generated_ms = clock.now() - started;
            render_tracked_depth = [this] { real_fg_frame(); };
            present_frame();
            const auto next = inspect();
            const auto next_blend = blend();
            render_tracked_depth = {};
            present_frame();
            log_status(phase, generated);
            std::printf("MEASURE native FG %s generated_after_ms=%llu real_capture=%llu generated_capture=%llu reused=%u blend real=%g generated=%g next=%g\n",
              phase, static_cast<unsigned long long>(generated_ms), static_cast<unsigned long long>(real.source.current.capture),
              static_cast<unsigned long long>(generated.source.current.capture), unsigned(generated.source.reused_depth),
              real_blend, generated_blend, next_blend);
            require(generated_ms > stall && active(real) && !real.source.reused_depth, "The real Present of a frame with a hitch did not show its own fresh FG copy");
            require(active(generated) && generated.source.reused_depth && generated.source.current.capture == real.source.current.capture,
              "The generated Present of a frame with a hitch did not hold that frame's own FG copy");
            require(active(next) && !next.source.reused_depth, "The next real frame after a hitch did not show its own FG copy");
            require(real_blend == 1.f && generated_blend == 1.f && next_blend == 1.f,
              "A hitch between a frame's FG evaluation and its generated Present lost or restarted the stereo strength");
          }
          std::puts("PASS FG On: a hitch before or after a frame's real Present keeps its own depth at its generated Present and full stereo strength");
          require_records_match_log("SLFG-pairs-hitch");
        }, {}});
      // Dynamic resolution (Assassin's Creed Shadows with FG on, 10-23): the
      // tagged extent of the same source changes every second real frame.
      // Each real Present has fresh depth of its own extent and each
      // generated one holds it with the real frame's scale; the matrix scale
      // stays active (a reset would recalibrate). The fixture crops one fixed
      // scene, so a smaller extent shows other content and the scale may
      // adapt to it within its rate bound. The provider reports the changes
      // on its render size line.
      run_script({"dynamic-resolution", 30000, {},
        [&] {
          const sunshine_streamline::extent drs[] = {{0, 0, selected->width, selected->height-3},
            {0, 0, selected->width*7/8, selected->height*7/8}, {0, 0, selected->width*3/4, selected->height*3/4}};
          for (unsigned pair = 0; pair < 12; ++pair) {
            active_area = drs[pair / 2 % 3];
            render_tracked_depth = [this] { real_fg_frame(); };
            present_frame(); const auto real = inspect();
            render_tracked_depth = {};
            present_frame(); const auto generated = inspect();
            if (pair % 2 == 0) log_status("SLFG-dynamic-resolution-generated", generated);
            require(active(real) && !real.source.reused_depth && active(generated) && generated.source.reused_depth &&
              generated.source.current.capture == real.source.current.capture && same_scale(generated.scale, real.scale),
              "A dynamic render size of the same FG source lost depth or reset its scale");
          }
          active_area = {0, 0, selected->width, selected->height-3};
          render_tracked_depth = [this] { real_fg_frame(); };
          // Its line (at most every 5 s) names the smallest extent of this run.
          const auto smallest = "active=" + std::to_string(drs[2].width) + 'x' + std::to_string(drs[2].height) + "..";
          require(reshade_log_contains({"Sunshine depth render size: changed=", smallest.c_str(), "provider=Streamline",
              "depth stays ready"}),
            "Dynamic render sizes produced no render size line");
        }, {}});
      // FG Off retires the FG source, and its finished copy is held as any
      // source's missing frame is (known gap C8 until 10-26, when FG Off
      // dropped it): color-only Presents hold it within its own source age,
      // and the first one after that age is mono, never a revived copy.
      status off_seed;
      std::uint64_t off_seed_returned{};
      run_script({"fg-off", 30000,
        [&] {
          off_seed = settle("SLFG-before-FG-off");
          off_seed_returned = tag_returned;
        },
        [&] {
          render_tracked_depth = {};
          configure_fg(false);
          held_fg(off_seed, "FG-off-without-new-depth");
          require(clock.now() - off_seed_returned < sunshine_freshness::source_age_ms,
            "Native FG-off fixture expired before its hold was observed");
          const auto expiry_at = off_seed_returned + sunshine_freshness::source_age_ms + 20;
          const auto before_expiry_wait = clock.now();
          if (before_expiry_wait < expiry_at) clock.hitch(expiry_at - before_expiry_wait);
          present_frame();
          const auto off = inspect(); log_status("FG-off-after-source-age", off);
          require(!off.ready() && !off.source.ready && !off.source.reused_depth,
            "Disabling FG held previous-frame depth past its source age for a color-only presentation");
        },
        [&] {
          active_area = {0, 0, selected->width, selected->height};
          render_tracked_depth = [this] { evaluated_frame(); };
          settle("SL-recovered-after-FG-off");
          // The add-on's one line for this FG mode change (10-28), at the
          // first fresh copy after it or a second later: the held and mono
          // Presents above show nowhere else (status lines come at most once
          // a second).
          require(reshade_log_contains({"Sunshine depth FG switch: viewport=", "->0 presents=", " held=", " mono="}),
            "FG Off logged no FG switch line");
          std::puts("PASS native SLFG 2x: actual cropped SDK depth, eight real/generated pairs with retained completed depth, FG-off hold within the source age and fresh SL recovery; no FX");
        }});
    }

    // Keep the original measured trajectory above unchanged. These additional
    // native presentations exercise the lifetime of the private display copy,
    // without an FX callback, injected readiness or synthetic GPU completion.
    void fg_cache() {
      status expiry_seed;
      std::uint64_t seed_started{}, seed_returned{};
      unsigned seed_frame{};
      run_script({"cache-expiry", 45000,
        [&] {
          configure_fg(true); render_tracked_depth = [this] { real_fg_frame(); };
          expiry_seed = settle("SLFG-cache-expiry-seed");
          seed_started = tag_started; seed_returned = tag_returned;
          seed_frame = fg_frame;
        },
        [&] {
          render_tracked_depth = {};
          unsigned holds{};
          std::uint64_t last_held{};
          do {
            held_fg(expiry_seed, holds ? nullptr : "SLFG-cache-expiry-first-hold");
            last_held = clock.now(); ++holds;
          } while (holds < 2 || last_held < seed_returned + 140);
          require(last_held >= seed_started && last_held - seed_started < sunshine_freshness::source_age_ms,
            "Native expiry fixture exhausted its source-age window before exercising repeated holds");
          log_status("SLFG-cache-expiry-last-hold", inspect());
          // The public passive status exposes identity, not the private capture tick.
          // Bracket the actual SDK tag instead: expiry after its upper time bound,
          // while the most recent successful hold is still young, distinguishes the
          // original capture lifetime from a TTL accidentally renewed on each hold.
          const auto expiry_at = seed_returned + sunshine_freshness::source_age_ms + 20;
          const auto before_expiry_wait = clock.now();
          if (before_expiry_wait < expiry_at) clock.hitch(expiry_at - before_expiry_wait);
          missing_fg("SLFG-cache-expired-after-repeated-holds");
          const auto expired = clock.now();
          require(expired >= expiry_at && expired >= last_held &&
            expired - last_held < sunshine_freshness::source_age_ms && fg_frame == seed_frame &&
            tag_started == seed_started && tag_returned == seed_returned,
            "Native expiry fixture did not distinguish the original capture age from renewed hold age");
          missing_fg("SLFG-cache-expired-no-revival");
          std::printf("MEASURE native FG cache expiry holds=%u tag_begin_ms=%llu tag_end_ms=%llu last_hold_ms=%llu expired_ms=%llu\n",
            holds, static_cast<unsigned long long>(seed_started), static_cast<unsigned long long>(seed_returned),
            static_cast<unsigned long long>(last_held), static_cast<unsigned long long>(expired));
        },
        [&] { recovered_fresh(expiry_seed, "SLFG-cache-expiry-fresh-recovery"); }});

      status reset_seed;
      std::uint64_t reset_seed_started{};
      unsigned reset_seed_frame{};
      run_script({"camera-reset", 45000,
        [&] {
          reset_seed = settle("SLFG-cache-reset-seed");
          reset_seed_started = tag_started;
          reset_seed_frame = fg_frame;
        },
        [&] {
          render_tracked_depth = {};
          held_fg(reset_seed, "SLFG-cache-reset-before-hold");
          // A reset ends temporal history, not the finished copy of an earlier
          // frame: like any gap, the copy is held only within its own source age.
          render_tracked_depth = [this] {
            require(last_token, "Native camera-reset fixture has no existing frame token");
            const auto constants = camera_constants(true);
            require(sl.constants(constants, *last_token, fg_viewport) == 0, "Camera reset changed the SDK result");
          };
          held_fg(reset_seed, "SLFG-cache-camera-reset-hold");
          render_tracked_depth = [this] {
            const auto constants = camera_constants(false);
            require(sl.constants(constants, *last_token, fg_viewport) == 0, "Camera recovery changed the SDK result");
          };
          held_fg(reset_seed, "SLFG-cache-camera-valid-without-depth");
          require(clock.now() - reset_seed_started < sunshine_freshness::source_age_ms,
            "Native camera-reset fixture expired before its holds were observed");
          render_tracked_depth = {};
          require(fg_frame == reset_seed_frame, "Camera-reset hold case accidentally produced a new real frame");
        },
        [&] { recovered_fresh(reset_seed, "SLFG-cache-camera-reset-fresh-recovery"); }});

      // FG Off and On again keep the finished copy as any gap does, within
      // its own source age only: past it nothing is revived.
      status mode_seed;
      unsigned mode_seed_frame{};
      std::uint64_t mode_seed_returned{};
      run_script({"mode-off-on", 45000,
        [&] {
          mode_seed = settle("SLFG-cache-mode-seed");
          mode_seed_frame = fg_frame;
          mode_seed_returned = tag_returned;
        },
        [&] {
          render_tracked_depth = {};
          held_fg(mode_seed, "SLFG-cache-mode-before-hold");
          configure_fg(false); held_fg(mode_seed, "SLFG-cache-mode-off");
          configure_fg(true); held_fg(mode_seed, "SLFG-cache-mode-on-without-depth");
          require(clock.now() - mode_seed_returned < sunshine_freshness::source_age_ms,
            "Native FG mode fixture expired before its holds were observed");
          const auto expiry_at = mode_seed_returned + sunshine_freshness::source_age_ms + 20;
          const auto before_expiry_wait = clock.now();
          if (before_expiry_wait < expiry_at) clock.hitch(expiry_at - before_expiry_wait);
          missing_fg("SLFG-cache-mode-on-expired");
          missing_fg("SLFG-cache-mode-on-no-revival");
          require(fg_frame == mode_seed_frame, "FG mode no-revival case accidentally produced a new real frame");
        },
        [&] {
          recovered_fresh(mode_seed, "SLFG-cache-mode-fresh-recovery");
          std::puts("PASS native FG cache: repeated holds cannot renew capture age; camera reset keeps the finished copy within its age; FG off/on keeps it within its age and cannot revive it; fresh copies recover all three intervals; no FX");
        }});
    }

    // The Witcher 3 pattern with FG off: each frame tags depth valid until
    // present, evaluates, then clears the tag before present, while another
    // viewport sends reset constants every frame. Neither the clear nor the
    // foreign reset is lost evidence, so every presentation has fresh depth.
    void fg_until_present_clear() {
      run_script({"until-present-clear-foreign-reset", 20000,
        [&] { configure_fg(false); },
        [&] {
          render_tracked_depth = [this] {
            using namespace sunshine_streamline;
            const abi_v2::viewport foreign_viewport{{nullptr, viewport_guid, 1}, 7};
            auto &token = begin_fg_frame("Until-present SDK did not supply a frame token");
            require(sl.constants(camera_constants(true), token, foreign_viewport) == 0 &&
                sl.constants(camera_constants(false), token, fg_viewport) == 0,
              "Until-present constants observation changed the SDK result");
            const auto resource = depth_resource();
            const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 0, 1, active_area};
            const auto command = reinterpret_cast<void *>(game_native_command);
            require(sl.global_tag(fg_viewport, &tag, 1, command) == 0, "Until-present tag observation changed the SDK result");
            const base_structure *inputs[]{&fg_viewport.base};
            supplied(game3d_continuity::sr_evaluate);
            require(sl.evaluate(0, token, inputs, 1, command) == 0, "Until-present evaluation changed the SDK result");
            const abi_v2::resource_tag cleared{{nullptr, tag_guid, 1}, nullptr, 0, 1, {}};
            require(sl.global_tag(fg_viewport, &cleared, 1, command) == 0, "Until-present clear changed the SDK result");
          };
          settle("SL-until-present-clear-foreign-reset");
          std::puts("PASS native SL provider: depth cleared after evaluation and another viewport's per-frame camera reset keep fresh depth every presentation; no FX");
        }, {}});
    }

    // Assassin's Creed Shadows with FG on (10-22): after its FG depth tag
    // each frame sends a global depth untag, a null Resource or one whose
    // native is null, with or without a command list (sl_core_api.h: a null
    // resource removes the tag). An untag is not a capture attempt: the FG
    // depth captured at the tag stays the viewport's source, so every
    // presentation keeps fresh FG depth.
    void fg_untag() {
      using namespace sunshine_streamline;
      com_ptr<ID3D12Resource> hudless;
      run_script({"untag", 110000,
        [&] { configure_fg(true); },
        [&] {
          for (const bool null_native : {false, true}) for (const bool untag_commands : {true, false}) {
            render_tracked_depth = [&] {
              real_fg_frame();
              abi_v2::resource empty{};
              const abi_v2::resource_tag untag{{nullptr, tag_guid, 1}, null_native ? &empty : nullptr, 0, 0, {}};
              require(sl.global_tag(fg_viewport, &untag, 1, untag_commands ? reinterpret_cast<void *>(game_native_command) : nullptr) == 0,
                "FG depth untag changed the SDK result");
            };
            settle(null_native ? untag_commands ? "SLFG-untag-null-native" : "SLFG-untag-null-native-without-commands" :
              untag_commands ? "SLFG-untag-null-resource" : "SLFG-untag-null-resource-without-commands");
          }
          // DLSS-G integrations tag HUD-less color every frame, possibly in the
          // same call as the depth untag. Only the call's depth tags make it an
          // untag, so a real color tag beside them keeps fresh FG depth too.
          {
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; desc.Width = width; desc.Height = height;
            desc.DepthOrArraySize = desc.MipLevels = 1; desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
            desc.SampleDesc.Count = 1; desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            const auto heap = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
            checked(game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
              D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(hudless.put())), "Create FG HUD-less input");
          }
          for (const bool untag_commands : {true, false}) {
            render_tracked_depth = [&] {
              real_fg_frame();
              abi_v2::resource color{}; color.base = {nullptr, resource_guid, 1};
              color.native = hudless.p; color.state = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
              color.width = width; color.height = height; color.native_format = DXGI_FORMAT_R10G10B10A2_UNORM;
              color.mip_levels = color.array_layers = 1;
              const abi_v2::resource_tag tags[]{{{nullptr, tag_guid, 1}, nullptr, 0, 0, {}},
                {{nullptr, tag_guid, 1}, &color, 2, 1, {0, 0, width, height}}};
              require(sl.global_tag(fg_viewport, tags, 2, untag_commands ? reinterpret_cast<void *>(game_native_command) : nullptr) == 0,
                "FG depth untag beside a HUD-less tag changed the SDK result");
            };
            settle(untag_commands ? "SLFG-untag-beside-hudless" : "SLFG-untag-beside-hudless-without-commands");
          }
          const abi_v2::resource_tag no_hudless{{nullptr, tag_guid, 1}, nullptr, 2, 0, {}};
          require(sl.global_tag(fg_viewport, &no_hudless, 1, nullptr) == 0, "HUD-less untag changed the SDK result");
          // A malformed tag that names a native resource is no untag: it is
          // refused at its call (an untag is not) and withdraws the frame's FG
          // observation. That refused tag is a missing frame (10-28): the copy
          // the frame's own tag made before it stays a legal source and stands
          // in, as any missing frame's lineage copy does, so every Present
          // shows that frame's fresh depth. Until 10-28 the refusal revoked
          // that copy: this case withdrew it from the supply log and required
          // that no Present showed fresh depth.
          const auto before_malformed = last_refusal().serial;
          render_tracked_depth = [this] {
            real_fg_frame();
            // A typed Resource of version 0 (a later version is read by its v1 fields).
            abi_v2::resource malformed{}; malformed.base = {nullptr, resource_guid, 0};
            malformed.type = texture_type(); malformed.native = selected->resource.p; malformed.state = unsigned(selected->state);
            malformed.width = selected->width; malformed.height = selected->height;
            const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &malformed, 0, 0, active_area};
            require(sl.global_tag(fg_viewport, &tag, 1, reinterpret_cast<void *>(game_native_command)) == 0,
              "Malformed FG depth tag changed the SDK result");
          };
          for (unsigned frame = 0; frame < 12; ++frame) {
            present_frame(); const auto s = inspect();
            if (!frame) log_status("SLFG-malformed-tag-after-depth", s);
            require(active(s) && !s.source.reused_depth && s.source.frame_generation_input,
              "The FG tag copy made before a malformed tag of its frame did not stand in for that refused tag");
          }
          const auto malformed_refusal = last_refusal();
          require(malformed_refusal.serial > before_malformed && malformed_refusal.viewport == fg_viewport.value &&
              malformed_refusal.frame_generation && malformed_refusal.where == sunshine_depth_refusal::gate::source,
            "A malformed FG tag naming a native was treated as an untag: it was not refused");
        },
        [&] {
          render_tracked_depth = [this] { real_fg_frame(); };
          settle("SLFG-recovered-after-malformed-tag");
          std::puts("PASS native SLFG untag: a null Resource or null native after each FG tag, with or without commands and beside a HUD-less tag, keeps fresh FG depth every presentation; a malformed tag is refused and withdraws the observation, and the frame's tag copy before it stands in; no FX");
        }});
    }

    // A ValidUntilPresent FG tag may legally arrive without a command list
    // (sl_core_api.h). Its declaration describes its state at its frame's
    // Present (owner ruling R2), so its copy is made on the Present queue
    // right before that Present (present_deferred): every Present shows its
    // own frame's fresh FG depth, nothing is refused, and the bounded
    // deferral line counts the copies. The matrix's S6 (until Stage 3 fix 2
    // the boundary was refused as boundary_without_commands).
    void fg_commandless_deferred() {
      run_script({"commandless-deferred", 30000, {},
        [&] {
          const auto before_commandless = last_refusal().serial;
          render_tracked_depth = [this] { commandless_fg_frame(); };
          const auto value = settle("SLFG-commandless-deferred");
          require(value.source.frame_generation_input && value.source.current.resource == native(*selected),
            "A command-less ValidUntilPresent FG tag was not copied before its frame's Present as FG depth");
          for (unsigned frame = 0; frame < 12; ++frame) {
            present_frame(); const auto s = inspect();
            require(active(s) && !s.source.reused_depth && s.source.frame_generation_input,
              "A Present of a command-less FG tag's frame did not show that frame's fresh FG depth");
          }
          const auto refused = last_refusal();
          require(refused.serial == before_commandless || refused.viewport != fg_viewport.value,
            "A command-less ValidUntilPresent FG tag was refused");
          require(reshade_log_number_above("Sunshine Streamline deferred tag copies:", "depth={deferred=", 0) &&
              reshade_log_number_above("Sunshine Streamline deferred tag copies:", " copied=", 0),
            "The deferred copies of a command-less FG tag were not counted");
        },
        [&] {
          render_tracked_depth = [this] { real_fg_frame(); };
          settle("SLFG-recovered-after-commandless-tag");
          std::puts("PASS native SLFG command-less tag: a ValidUntilPresent FG tag without a command list is copied before its frame's Present and every Present shows its fresh FG depth; no FX");
        }});
    }

    // A ValidUntilPresent or ValidUntilEvaluate declaration describes the
    // tag's later use (its frame's Present, its evaluate: sl_core_types.h),
    // not its tag call, so where the call's own list records another state
    // the tag call copies the tag from that state (api_contract.h
    // tag_call_proof): every Present shows its frame's fresh FG depth, nothing
    // is refused, and the bounded tag-call line counts the copies. The
    // matrix's S11 (until Stage 3 fix 4 the copy was refused as
    // conflicting_state and the FG source withdrawn).
    void fg_tag_call_recorded_state() {
      run_script({"tag-call-recorded-state", 60000, {},
        [&] {
          for (const std::uint32_t lifecycle : {1u, 2u}) {
            const auto before = last_refusal().serial;
            render_tracked_depth = [this, lifecycle] { recorded_state_fg_frame(lifecycle); };
            const auto value = settle(lifecycle == 1 ? "SLFG-tag-call-recorded-state" : "SLFG-tag-call-recorded-state-until-evaluate");
            require(value.source.frame_generation_input && value.source.current.resource == native(*selected),
              "A longer-lived FG tag was not copied at its call from the state its list recorded");
            for (unsigned frame = 0; frame < 12; ++frame) {
              present_frame(); const auto s = inspect();
              require(active(s) && !s.source.reused_depth && s.source.frame_generation_input,
                "A Present of an FG tag copied from its recorded state did not show that frame's fresh FG depth");
            }
            const auto refused = last_refusal();
            require(refused.serial == before || refused.viewport != fg_viewport.value,
              "An FG tag whose list recorded another state than its declaration of the later use was refused");
          }
          require(reshade_log_number_above("Sunshine Streamline FG tag-call copies:", "recorded_over_declared=", 0),
            "The FG tag-call copies made from a recorded state over the declaration were not counted");
          // A tag its list records in a write state (UNORDERED_ACCESS) may be
          // written again before its frame's Present: a ValidUntilPresent one
          // is copied right before that Present instead, whose content its
          // declaration promises, and an UntilEvaluate one still at its call
          // (S11). Every Present shows its frame's fresh FG depth either way.
          // The deferred line's depth copies (its first " copied="), which
          // only an accepted copy before a frame's Present counts.
          const auto deferred_depth = [&] {
            std::uint64_t most = 0;
            for (const auto &line : reshade_log_lines({"Sunshine Streamline deferred tag copies:"}))
              most = std::max(most, number_after(line, " copied=", "depth={"));
            return most;
          };
          for (const std::uint32_t lifecycle : {2u, 1u}) {
            const auto before = last_refusal().serial;
            const auto deferred_before = deferred_depth();
            render_tracked_depth = [this, lifecycle] { recorded_state_fg_frame(lifecycle, true); };
            const auto value = settle(lifecycle == 1 ? "SLFG-tag-call-recorded-write" : "SLFG-tag-call-recorded-write-until-evaluate");
            require(value.source.frame_generation_input && value.source.current.resource == native(*selected),
              "A longer-lived FG tag its list records in a write state was not copied");
            for (unsigned frame = 0; frame < 12; ++frame) {
              present_frame(); const auto s = inspect();
              require(active(s) && !s.source.reused_depth && s.source.frame_generation_input,
                "A Present of an FG tag its list records in a write state did not show that frame's fresh FG depth");
            }
            const auto refused = last_refusal();
            require(refused.serial == before || refused.viewport != fg_viewport.value,
              "An FG tag its list records in a write state was refused");
            if (lifecycle == 1)
              require(reshade_log_number_above("Sunshine Streamline deferred tag copies:", " copied=", deferred_before),
                "A ValidUntilPresent FG tag its list records in a write state was not copied before its frame's Present");
          }
        },
        [&] {
          render_tracked_depth = [this] { real_fg_frame(); };
          settle("SLFG-recovered-after-recorded-state");
          std::puts("PASS native SLFG tag-call state: a ValidUntilPresent or ValidUntilEvaluate FG tag whose list records another state than its declaration of the later use is copied at its call from the recorded state, a ValidUntilPresent one its list records in a write state before its frame's Present, and every Present shows its fresh FG depth; no FX");
        }});
    }

    // Assassin's Creed Shadows with FG on (10-22): FG options stay on, but
    // no FG depth tag is copied (here: sent without a command list, whose
    // copy before the frame's Present the same frame's untag cancels, R7)
    // and then untagged, while the same viewport's SR evaluation tags its
    // own depth with commands. FG owns that viewport's depth only for the
    // frames it supplied: a frame without an FG copy turns its scope silent,
    // so the same viewport's SR evaluations are nominated again, and FG keeps
    // the viewport only while its last copy can be held (the source age);
    // then SR supplies depth (until 10-24 the scope stayed live for a second
    // after its last copy, with neither FG nor SR depth). An accepted FG copy
    // takes ownership back at once, and SR stays shut out while FG copies
    // keep arriving.
    void fg_silent_scope() {
      run_script({"silent-scope", 80000, {},
        [&] {
          render_tracked_depth = [this] { fallback_frame(false, true); };
          const auto losses_before_takeover = readiness_losses();
          // The first frame's SR evaluation still came while the previous
          // frame's FG copy owned the viewport; the next ones' SR copies are
          // fresh, yet every Present holds the last FG copy until it is older
          // than the source age, and SR's fresh depth follows; the provider's
          // depth never lapses meanwhile.
          {
            const auto started = clock.now();
            status first;
            unsigned held = 0;
            for (;; ++held) {
              present_frame(); const auto s = inspect();
              if (!held) {
                log_status("SLFG-silent-scope-first-frame", s);
                first = s;
              }
              require(s.source.selected && s.source.ready, "A frame without an FG copy lost depth");
              if (!s.source.frame_generation_input) {
                log_status("SLFG-silent-scope-SR-takeover", s);
                require(!s.source.reused_depth, "SR's takeover did not show its fresh depth");
                break;
              }
              require(s.source.reused_depth && s.source.current.capture == first.source.current.capture,
                "A frame without an FG copy did not hold the last FG copy");
              require(clock.now() - started < 2 * sunshine_freshness::source_age_ms,
                "FG's last copy kept SR depth out past the source age");
            }
            require(held >= 2, "SR took over at the first frame whose SR copy was fresh, while FG's last copy could be held");
            std::printf("MEASURE native-provider SLFG-silent-scope-FG-held presents=%u ms=%llu\n", held,
              static_cast<unsigned long long>(clock.now() - started));
          }
          settle_route("SLFG-silent-scope-SR-depth", false);
          require(readiness_losses() == losses_before_takeover, "SR's takeover of a viewport without FG copies lost depth");
          require(reshade_log_contains({"Sunshine Streamline frame generation depth scope: silent viewport=0"}) &&
              reshade_log_number_above("Sunshine Streamline deferred tag copies:", "cancelled_by_untag=", 0),
            "The silent FG scope or its untag-cancelled deferred copies were not logged");
          // Its generated Presents (no SL call, no depth draw) hold the real
          // frame's SR copy exactly as FG depth is held, at 2x and 3x, also while
          // the game window is in the background: the export stop invalidates
          // reuse once, never on every Present. Assassin's Creed Shadows (10-23)
          // logged a readiness loss on every generated Present for the 42 s its
          // window was in the background (no_retained_depth).
          const auto losses_before_cadence = readiness_losses();
          silent_cadence("SLFG-silent-scope-SR-generated-2x", 1);
          silent_cadence("SLFG-silent-scope-SR-generated-3x", 2);
          // The window leaves the foreground: one real Present stops the export
          // (its pause line, then one reuse invalidation of a fresh copy, which
          // stays ready); the next real frame arms the hold again.
          const auto pauses = reshade_log_count({"Sunshine SBS: export inactive (not_foreground"});
          set_foreground(nullptr);
          render_tracked_depth = [this] { fallback_frame(false, true); };
          present_frame();
          require(active(inspect()), "The export stop withdrew a fresh SR copy");
          for (const auto until = clock.now() + 7000;
              reshade_log_count({"Sunshine SBS: export inactive (not_foreground"}) == pauses && clock.now() < until;) {
            present_frame();
            require(active(inspect()), "A real Present in the background lost its fresh SR depth");
          }
          require(reshade_log_count({"Sunshine SBS: export inactive (not_foreground"}) == pauses + 1,
            "The fixture's focus loss did not stop the export exactly once");
          silent_cadence("SLFG-silent-scope-SR-background-2x", 1);
          silent_cadence("SLFG-silent-scope-SR-background-3x", 2);
          set_foreground(window);
          silent_cadence("SLFG-silent-scope-SR-foreground-again-2x", 1);
          require(readiness_losses() == losses_before_cadence,
            "Silent-scope generated Presents logged a readiness loss or a reuse invalidation");
          // Assassin's Creed Shadows (10-24): a single accepted FG copy amid
          // frames without one. Its frame shows it, and FG keeps the viewport
          // while that copy can be held: the next frames hold it (their SR
          // copies wait) until it is older than the source age, and SR depth
          // returns then, without a readiness loss. A single copy grants no
          // second of FG ownership, which then had neither FG nor SR depth.
          const auto losses_before_stray = readiness_losses();
          unsigned unrendered = 0, presents = 0;
          for (unsigned round = 0; round != 4; ++round) {
            render_tracked_depth = [this] { fallback_frame(true, true); };
            present_frame(); const auto stray = inspect();
            if (!round) log_status("SLFG-stray-FG-copy", stray);
            require(stray.source.selected && stray.source.ready && !stray.source.reused_depth &&
                stray.source.frame_generation_input, "A frame's accepted FG copy did not show at its Present");
            unrendered += unsigned(!stray.ready()); ++presents;
            render_tracked_depth = [this] { fallback_frame(false, true); };
            const auto started = clock.now();
            unsigned held = 0;
            for (;; ++held) {
              present_frame(); const auto s = inspect();
              unrendered += unsigned(!s.ready()); ++presents;
              require(s.source.selected && s.source.ready, "A frame after a single FG copy lost depth");
              if (!s.source.frame_generation_input) {
                if (!round) log_status("SLFG-stray-FG-copy-SR-again", s);
                require(!s.source.reused_depth, "SR's return after a single FG copy did not show its fresh depth");
                break;
              }
              require(s.source.reused_depth && s.source.current.capture == stray.source.current.capture,
                "The frames after a single FG copy did not hold it");
              require(clock.now() - started < 2 * sunshine_freshness::source_age_ms,
                "A single FG copy kept SR depth out past the source age");
            }
            require(held >= 2, "SR returned at the first frame whose SR copy was fresh, while the FG copy could be held");
          }
          require(readiness_losses() == losses_before_stray, "A single FG copy amid frames without one lost depth");
          // Both copies are one camera's depth, so every switch keeps the
          // placement (until 12-26 each restarted its calibration: about 1 s
          // flat, then a fade).
          std::printf("MEASURE native-provider SLFG-stray-FG-copy presents=%u unrendered=%u\n", presents, unrendered);
          require(!unrendered, "A switch between a viewport's FG and SR depth restarted its placement calibration");
          settle_route("SLFG-stray-FG-copy-settled", false);
          // Assassin's Creed Shadows (10-24): DLSS-G presents earlier frames on
          // its own thread while the game's SR evaluation records the copy of
          // its own local depth input; with dynamic resolution that recording
          // allocates new storage without the lock, so such a Present often
          // lands in between. The evaluation supplied that input, so the
          // Present cannot end its lifetime: every such real frame keeps its
          // fresh SR depth (until 10-24 its copy was refused as
          // unsupported_lifetime, which also raised the source gap mark).
          const auto present_before_copy = reinterpret_cast<void (*)()>(GetProcAddress(
            GetModuleHandleW(L"SunshineSBSTest.addon64"), "SunshineStreamlineTestPresentBeforeNextCopy"));
          require(present_before_copy, "The test add-on lacks its Present-before-copy hook");
          const auto losses_before_landing = readiness_losses();
          for (unsigned round = 0; round != 4; ++round) {
            render_tracked_depth = [this] { fallback_frame(false, true); };
            present_before_copy();
            present_frame(); const auto s = inspect();
            if (!round) log_status("SLFG-silent-scope-Present-during-SR-copy", s);
            require(active(s) && !s.source.reused_depth && !s.source.frame_generation_input,
              "A Present landing while an SR evaluation copied its own local depth input refused that copy");
          }
          require(readiness_losses() == losses_before_landing,
            "A Present landing while an SR evaluation copied its own local depth input lost depth");
          std::puts("PASS native SL local input: a Present of an earlier frame landing while an SR evaluation records "
            "the copy of its own local depth input leaves that copy current; every such real frame shows its fresh SR "
            "depth; no FX");
          std::puts("PASS native SLFG single copy: one accepted FG copy amid frames without one shows at its Present, is held "
            "while it is younger than the source age and SR depth returns then; no readiness loss; no FX");
        },
        [&] {
          render_tracked_depth = [this] { fallback_frame(true, true); };
          settle_route("SLFG-accepted-copy-owns-again", true);
          status owned;
          for (unsigned frame = 0; frame < 30; ++frame) {
            present_frame(); owned = inspect();
            require(active(owned) && owned.source.frame_generation_input,
              "SR depth competed with a viewport whose FG copies keep being accepted");
          }
          require(reshade_log_contains({"Sunshine Streamline frame generation depth scope: live viewport=0"}),
            "The FG scope's return to live was not logged");
          // FG copies keep arriving, with an occasional frame without one (here
          // two in a row, so the second one's SR evaluation comes while the
          // scope is silent and its SR copy is fresh). FG keeps its viewport:
          // each such frame holds the last FG copy, every Present renders, and
          // the placement keeps its scale. Until 10-25 the second such frame
          // switched to SR depth and the next FG copy switched back, each
          // switch restarting the placement calibration.
          const auto losses_before_misses = readiness_losses();
          for (unsigned round = 0; round != 6; ++round)
            for (unsigned frame = 0; frame != 4; ++frame) {
              const bool copy = frame < 2;
              if (copy) render_tracked_depth = [this] { fallback_frame(true, true); };
              else render_tracked_depth = [this] { fallback_frame(false, true); };
              present_frame(); const auto s = inspect();
              if (!round) log_status(copy ? "SLFG-occasional-miss-copy" : "SLFG-occasional-miss-held", s);
              require(active(s) && s.source.frame_generation_input && s.source.reused_depth == !copy &&
                  same_scale(s.scale, owned.scale),
                "A frame without an FG copy amid accepted ones switched its viewport's depth or restarted its placement");
            }
          require(readiness_losses() == losses_before_misses, "Occasional frames without an FG copy lost depth");
          render_tracked_depth = [this] { fallback_frame(true, true); };
          std::puts("PASS native SLFG occasional miss: two frames without an FG copy amid accepted ones hold the last FG "
            "copy, six times, with every Present rendered at the same scale; no readiness loss; no FX");
        }});
    }

    // DLSS-G's own NGX evaluation (feature 11) of each real frame, as in
    // Assassin's Creed Shadows (10-23): the game tags FG depth without a
    // command list and untags it (the untag cancels the copy deferred to the
    // frame's Present, R7), tags HUD-less and Backbuffer without a command
    // list (copied before the frame's Present, R2), its SR evaluation tags
    // its own depth, and DLSS-G evaluates DLSSG.Depth (with
    // DLSSG.DepthInverted and DLSSG.DepthSubrect*), DLSSG.HUDLess and
    // DLSSG.Backbuffer on its own command list. DLSS-G's copies are made only
    // in a state observed on that list. Without one its depth is refused,
    // counted, and nothing changes: the silent scope keeps SR depth, and the
    // game's own HUD-less/Backbuffer tags still reach UI detection as one
    // exact batch. With one, DLSSG.Depth is the FG source (its accepted
    // copies keep the scope live, so SR stays out and the command-less tag
    // withdraws nothing), generated Presents hold it, and once the same
    // frame untags the game's UI tags its own HUD-less/Backbuffer pair
    // reaches UI detection as one exact batch.
    void fg_dlssg_evaluation() {
      using namespace sunshine_streamline;
      const auto exe = GetModuleHandleW(nullptr);
      const auto ngx_create = reinterpret_cast<decltype(&NVSDK_NGX_D3D12_CreateFeature)>(
        GetProcAddress(exe, "NVSDK_NGX_D3D12_CreateFeature"));
      const auto ngx_evaluate = reinterpret_cast<decltype(&NVSDK_NGX_D3D12_EvaluateFeature)>(
        GetProcAddress(exe, "NVSDK_NGX_D3D12_EvaluateFeature"));
      const auto ngx_release = reinterpret_cast<decltype(&NVSDK_NGX_D3D12_ReleaseFeature)>(
        GetProcAddress(exe, "NVSDK_NGX_D3D12_ReleaseFeature"));
      require(ngx_create && ngx_evaluate && ngx_release, "DLSS-G fixture lacks its exported NGX entry points");
      auto color = backbuffers[0]->GetDesc();
      color.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      const auto heap = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
      com_ptr<ID3D12Resource> hudless, backbuffer;
      checked(game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &color, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
        nullptr, IID_PPV_ARGS(hudless.put())), "Create the DLSS-G HUD-less input");
      checked(game->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &color, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
        nullptr, IID_PPV_ARGS(backbuffer.put())), "Create the DLSS-G Backbuffer input");
      // The DLSSG.* keys the DLSS-G helpers set (nvsdk_ngx_helpers_dlssg_d3d.h):
      // one real frame per evaluation, inverted depth, and its subrect each frame.
      ngx_fixture::parameters inputs;
      inputs.set_resource("DLSSG.Depth", selected->resource.p);
      inputs.set_resource("DLSSG.HUDLess", hudless.p);
      inputs.set_resource("DLSSG.Backbuffer", backbuffer.p);
      inputs.set_ui("DLSSG.DepthInverted", 1);
      inputs.set_ui("DLSSG.MultiFrameIndex", 1);
      inputs.set_ui("DLSSG.MultiFrameCount", 1);
      void *feature{};
      bool observed_state = false, tag_commands = false;
      // DLSS-G's own COMPUTE recordings on its own compute queue, as Streamline
      // runs them in Assassin's Creed Shadows (10-24: every DLSSG.Depth copy
      // refused as command_type). The game's work runs first. Like
      // Streamline, DLSS-G cycles a ring of recordings and resets each one
      // only when it records into it again, frames after its work completed,
      // so the Present queue can read a frame's copy only then.
      bool on_compute = false;
      queue_ring<3> dlssg_ring;
      dlssg_ring.create(game.p, D3D12_COMMAND_LIST_TYPE_COMPUTE);
      // Engaged, every frame boundary waits for the ring's work, and so does
      // C3b's wait before each Present (main()).
      const auto dlssg_watch = clock.watch("dlssg_ring", dlssg_ring);
      // The game's HUD-less and Backbuffer tags: without a command list (as in
      // Shadows), the same followed by the same frame's null untag of both
      // kinds (which cancels their copies deferred to the frame's Present,
      // R7), or on its list.
      enum class ui_tags_form { commandless, untagged, listed } ui_tags = ui_tags_form::commandless;
      const auto evaluations_before = ngx_fixture::evaluated;
      const auto dlssg_frame = [&] {
        fallback_frame(tag_commands, true);
        auto *list = reinterpret_cast<ID3D12GraphicsCommandList *>(game_native_command);
        // The game's own HUD-less (2) and Backbuffer (53) tags, in their
        // declared state: command-less as in Shadows, or on the game's list.
        const auto color_resource = [&](ID3D12Resource *native) {
          abi_v2::resource value{}; value.base = {nullptr, resource_guid, 1};
          value.type = texture_type(); value.native = native;
          value.state = unsigned(D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
          value.width = width; value.height = height;
          value.native_format = unsigned(color.Format); value.mip_levels = value.array_layers = 1;
          return value;
        };
        const auto hudless_resource = color_resource(hudless.p), backbuffer_resource = color_resource(backbuffer.p);
        const abi_v2::resource_tag tags[]{{{nullptr, tag_guid, 1}, &hudless_resource, 2, 1, {0, 0, width, height}},
          {{nullptr, tag_guid, 1}, &backbuffer_resource, 53, 1, {0, 0, width, height}}};
        require(sl.global_tag(fg_viewport, tags, 2,
            ui_tags == ui_tags_form::listed ? reinterpret_cast<void *>(game_native_command) : nullptr) == 0,
          "The HUD-less and Backbuffer tags changed the SDK result");
        if (ui_tags == ui_tags_form::untagged) {
          const abi_v2::resource_tag untags[]{{{nullptr, tag_guid, 1}, nullptr, 2, 1, {}}, {{nullptr, tag_guid, 1}, nullptr, 53, 1, {}}};
          require(sl.global_tag(fg_viewport, untags, 2, nullptr) == 0, "The HUD-less and Backbuffer untags changed the SDK result");
        }
        if (!feature)
          require(ngx_create(list, 11, &inputs, &feature) == ngx_fixture::success && feature, "DLSS-G feature creation failed");
        require(selected->state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS, "DLSS-G fixture depth left its UAV state");
        inputs.set_ui("DLSSG.DepthSubrectBaseX", active_area.left);
        inputs.set_ui("DLSSG.DepthSubrectBaseY", active_area.top);
        inputs.set_ui("DLSSG.DepthSubrectWidth", active_area.width);
        inputs.set_ui("DLSSG.DepthSubrectHeight", active_area.height);
        // DLSS-G's recording transitions its inputs, as Streamline's DLSS-G
        // plugin does; without that no state is observed on it.
        constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        if (on_compute) {
          // Only the depth: the UI inputs' shader-resource state names the
          // pixel-shader state, which a compute list cannot.
          submit(false); begin_commands();
          std::uint64_t native{};
          const auto n = dlssg_ring.open_next(native);
          auto *compute = reinterpret_cast<ID3D12GraphicsCommandList *>(native);
          if (observed_state) transition(compute, selected->resource.p, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, read);
          if (observed_state) supplied_elsewhere(game3d_continuity::dlssg_input);
          if (observed_state) fg_copy_tick = clock.now();
          require(ngx_evaluate(compute, feature, &inputs, nullptr) == ngx_fixture::success,
            "DLSS-G's compute evaluation observation changed the SDK result");
          if (observed_state) transition(compute, selected->resource.p, read, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          dlssg_ring.execute(n);
          if (observed_state) completes(game3d_continuity::dlssg_input, dlssg_ring.completion());
          return;
        }
        if (observed_state) {
          transition(list, selected->resource.p, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, read);
          transition(list, hudless.p, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, read);
          transition(list, backbuffer.p, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, read);
          supplied(game3d_continuity::dlssg_input);
          fg_copy_tick = clock.now();
        }
        require(ngx_evaluate(list, feature, &inputs, nullptr) == ngx_fixture::success,
          "DLSS-G evaluation observation changed the SDK result");
        if (observed_state) {
          transition(list, selected->resource.p, read, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          transition(list, hudless.p, read, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
          transition(list, backbuffer.p, read, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        }
      };
      std::uint64_t before_dlssg{};
      run_script({"dlssg-evaluation", 160000,
        [&] {
          before_dlssg = last_refusal().serial;
          render_tracked_depth = dlssg_frame;
          settle_route("DLSSG-unobserved-state-SR-depth", false);
        },
        [&] {
          for (unsigned frame = 0; frame < 30; ++frame) {
            present_frame(); const auto s = inspect();
            require(active(s) && !s.source.reused_depth && !s.source.frame_generation_input,
              "DLSS-G depth without an observed state changed the viewport's SR depth");
          }
          {
            // DLSS-G's evaluation is each frame's last call: its refusal is the newest.
            namespace refusal = sunshine_depth_refusal;
            const auto refused = last_refusal();
            std::printf("MEASURE native-provider DLSSG-unobserved-refusal provider=%u gate=%u class=%u name=%s stage=%u status=%u fg=%u serial=%llu\n",
              unsigned(refused.provider), unsigned(refused.where), unsigned(refused.reason), refused.name, unsigned(refused.stage),
              unsigned(refused.status), unsigned(refused.frame_generation), static_cast<unsigned long long>(refused.serial));
            require(refused.serial > before_dlssg && refused.provider == refusal::adapter::dlss_g &&
                refused.where == refusal::gate::capture && refused.stage == sunshine_streamline::depth_capture::record_stage::missing_state &&
                refused.reason == refusal::reason_class::state_unprovable && refused.frame_generation,
              "The refusal query did not report DLSS-G's unobserved depth as a state_unprovable capture refusal");
          }
          require(reshade_log_contains({"Sunshine NGX depth:", "dlssg_depth={copied=0 inner_frames=0 refused=missing_state:"}),
            "Refused DLSS-G depth copies were not counted by their missing_state reason");
          // The game's command-less HUD-less and Backbuffer tags, copied before
          // their frame's Present, reach UI detection as one exact batch
          // although DLSS-G's own copies are refused (U2), and keep their
          // kinds' precedence over DLSS-G's inputs.
          require(reshade_log_number_above("Sunshine UI capture gate:", "hudless_presents={batch=", 0, 12000),
            "The game's command-less HUD-less tag did not reach UI detection with its same-batch Backbuffer");
          require(reshade_log_number_above("Sunshine Streamline deferred tag copies:", "ui={deferred=", 0) &&
              reshade_log_number_above("Sunshine Streamline deferred tag copies:", "cancelled_by_untag=", 0),
            "The command-less UI tags' deferred copies, or the FG depth tag's cancelled one, were not counted");
          observed_state = true;
          settle_route("DLSSG-evaluation-owns-FG-depth", true);
          for (unsigned pair = 0; pair < 6; ++pair) {
            render_tracked_depth = dlssg_frame;
            present_frame(); const auto real = inspect();
            require(active(real) && !real.source.reused_depth && real.source.frame_generation_input,
              "A real Present lost DLSS-G's FG depth or let SR depth compete with it");
            render_tracked_depth = {};
            present_frame(); const auto generated = inspect();
            if (!pair) log_status("DLSSG-evaluation-generated-hold", generated);
            require(active(generated) && generated.source.reused_depth && generated.source.frame_generation_input &&
                generated.source.current.capture == real.source.current.capture && same_scale(generated.scale, real.scale),
              "A generated Present did not hold its real frame's DLSS-G depth");
          }
          render_tracked_depth = dlssg_frame;
          require(reshade_log_number_above("Sunshine NGX depth:", "dlssg_depth={copied=", 0),
            "Accepted DLSS-G depth copies were not counted");
          // When the same frame untags the game's own UI tags, their deferred
          // copies are cancelled and DLSS-G's HUD-less and Backbuffer are its UI
          // inputs.
          ui_tags = ui_tags_form::untagged;
          require(reshade_log_number_above("Sunshine NGX depth:", "dlssg_ui={offered=", 0) &&
              reshade_log_number_above("Sunshine NGX depth:", " captured=", 0),
            "DLSS-G's HUD-less and Backbuffer were not captured for UI detection");
          require(reshade_log_number_above("Sunshine UI capture gate:", "hudless_presents={batch=", 0, 12000),
            "DLSS-G's HUD-less image did not reach UI detection with its same-evaluation Backbuffer as an exact pair");
          {
            // The frame record's UI rows name that exact pair: DLSS-G's own
            // HUD-less offered as a same-batch pair, with its Backbuffer.
            using sunshine_game3d::source_slot;
            const auto exact_pair = [&] {
              const auto &r = newest_record();
              const auto &hudless_row = r[source_slot::hudless], &backbuffer_row = r[source_slot::backbuffer];
              return hudless_row.state == sunshine_game3d::source_state::ready && !std::strcmp(hudless_row.reason, "batch") &&
                hudless_row.key.api == sunshine_game3d::source_api::ngx &&
                backbuffer_row.state == sunshine_game3d::source_state::ready &&
                backbuffer_row.key.api == sunshine_game3d::source_api::ngx;
            };
            bool paired = false;
            for (const auto until = clock.now() + 3000; !paired && clock.now() < until;) {
              present_frame(); paired = exact_pair();
            }
            if (!paired) log_record("DLSSG-exact-pair", newest_record());
            require(paired, "The frame record did not name DLSS-G's same-batch HUD-less pair the gate line counted");
          }
          // The game's own HUD-less and Backbuffer tags copy on its command list
          // (as in a game whose Streamline UI tags already work with FG on): per
          // kind the tag keeps precedence, as for depth. The evaluation offers
          // neither input again (dlssg_ui tag_copied), so no second full-size
          // copy competes for the kind's two snapshots, and UI detection keeps
          // the tags' own same-batch pair.
          ui_tags = ui_tags_form::listed;
          for (const auto settled = clock.now() + 300; clock.now() < settled;) present_frame();
          const auto ngx_lines = [&] { return reshade_log_lines({"Sunshine NGX depth:", "dlssg_ui={offered="}); };
          const auto gate_lines = [&] { return reshade_log_lines({"Sunshine UI capture gate:", "hudless_presents={batch="}); };
          const auto wait_lines = [&](const auto &lines, std::size_t count) {
            for (const auto until = clock.now() + 16000; lines().size() < count && clock.now() < until;) present_frame();
            auto found = lines();
            require(found.size() >= count, "The bounded NGX or UI capture gate line stopped while Streamline tags copied UI");
            return found;
          };
          const auto ngx_start = ngx_lines().size(), gate_start = gate_lines().size();
          // Every frame between two NGX lines written after the switch had the tags' copies.
          const auto ngx = wait_lines(ngx_lines, ngx_start + 2);
          const auto &first_line = ngx[ngx_start], &second_line = ngx[ngx_start + 1];
          const auto ui_field = [](const std::string &line, const char *field) { return number_after(line, field, "dlssg_ui={"); };
          require(ui_field(second_line, "offered=") == ui_field(first_line, "offered=") &&
              ui_field(second_line, " captured=") == ui_field(first_line, " captured=") &&
              ui_field(second_line, "tag_copied:") > ui_field(first_line, "tag_copied:"),
            "DLSS-G's evaluation offered a HUD-less or Backbuffer input the game's own Streamline tags had copied");
          // A gate window wholly after the switch: the tags' exact pairs.
          const auto gate = wait_lines(gate_lines, gate_start + 2);
          require(number_after(gate[gate_start + 1], "hudless_presents={batch=") > 0,
            "The Streamline tags' HUD-less image did not reach UI detection with its same-batch Backbuffer");
          const auto captured_behind_tags = ui_field(second_line, " captured=");
          ui_tags = ui_tags_form::untagged;
          // An FG tag with a command list copies the frame first and keeps
          // precedence: the evaluation adds no second copy (tag_copied). The
          // UI tags are untagged again in their frame: DLSS-G's UI inputs are
          // captured again at once.
          tag_commands = true;
          settle_route("DLSSG-evaluation-behind-FG-tag-copies", true);
          require(reshade_log_contains({"Sunshine NGX depth:", "dlssg_depth={copied=", "tag_copied:"}),
            "DLSS-G's evaluation copied a frame its Streamline FG tag had already copied");
          require(reshade_log_number_above("Sunshine NGX depth:", " captured=", captured_behind_tags),
            "Untagged Streamline UI tags did not hand their kinds back to DLSS-G's evaluation");
          tag_commands = false;
          ui_tags = ui_tags_form::commandless;
          // DLSS-G evaluates on its own COMPUTE list (N7). Its depth observed
          // there in a state a compute list may use is copied on that list:
          // its own compute queue takes a fence at the copy's submission, and
          // the Present queue reads its copy-out on that queue once that fence
          // completed, without DLSS-G's Reset of the recording (which here
          // comes when it records into that ring entry again, three frames
          // later; docs/reshade-sbs.md, Copy-out on the producer queue).
          // DLSSG.Depth owns the FG scope from it as from a direct list once
          // its first copy is readable, so SR depth stays until then and the
          // handover loses no depth. Every real Present whose frame's compute
          // work completed (the fixture waits for it, as a GPU ahead of the
          // Present has) shows that frame's own copy, and generated Presents
          // hold it. With the copy refused as command_type (before N7) the
          // scope stays silent and SR depth stays.
          {
            // SR owns the viewport first: DLSS-G's depth, unobserved on its
            // compute list, is refused.
            observed_state = false; on_compute = true;
            settle_route("DLSSG-compute-list-unobserved-SR-depth", false);
            const auto losses = readiness_losses();
            const auto copied_lines = reshade_log_lines({"Sunshine NGX depth:", "dlssg_depth={copied="}).size();
            observed_state = true;
            settle_route("DLSSG-compute-list-owns-FG-depth", true);
            for (unsigned pair = 0; pair < 6; ++pair) {
              render_tracked_depth = [&] { dlssg_frame(); dlssg_ring.finish(); };
              present_frame(); const auto real = inspect();
              require(active(real) && !real.source.reused_depth && real.source.frame_generation_input,
                "A real Present lost DLSS-G's compute-list FG depth or let SR depth compete with it");
              render_tracked_depth = {};
              present_frame(); const auto generated = inspect();
              require(active(generated) && generated.source.reused_depth && generated.source.frame_generation_input &&
                  generated.source.current.capture == real.source.current.capture && same_scale(generated.scale, real.scale),
                "A generated Present did not hold its real frame's compute-list DLSS-G depth");
            }
            render_tracked_depth = dlssg_frame;
            // A whole NGX line written after the switch: no command_type refusal in it.
            const auto copied = [&] { return reshade_log_lines({"Sunshine NGX depth:", "dlssg_depth={copied="}); };
            for (const auto until = clock.now() + 16000; copied().size() < copied_lines + 2 && clock.now() < until;)
              present_frame();
            const auto lines = copied();
            require(lines.size() >= copied_lines + 2, "The bounded NGX line stopped during DLSS-G's compute evaluations");
            const auto depth_part = [](const std::string &line) {
              const auto at = line.find("dlssg_depth={");
              return line.substr(at, line.find('}', at) - at);
            };
            const auto first_part = depth_part(lines[copied_lines]), second_part = depth_part(lines[copied_lines + 1]);
            require(number_after(second_part, "copied=") > number_after(first_part, "copied=") &&
                second_part.find("command_type") == std::string::npos,
              "DLSS-G's compute-list depth was refused for its list type or not counted as copied");
            require(readiness_losses() == losses,
              "DLSS-G's compute-list depth lost depth readiness, also at its handover from SR depth");
            on_compute = false;
            dlssg_ring.drain();
          }
          // Refused again: the scope falls silent and SR depth returns.
          observed_state = false;
          settle_route("DLSSG-refused-again-SR-depth", false);
        },
        [&] {
          // Under frame generation a command-less ValidUntilPresent FG tag
          // waits for its frame's Present, the first after DLSS-G evaluated
          // that frame. A Present after the game's work but before that
          // evaluation (an earlier frame's paced or generated Present, while
          // the game submits the next frame) does not take its copy.
          const auto evaluate_only = [&] {
            require(ngx_evaluate(reinterpret_cast<ID3D12GraphicsCommandList *>(game_native_command), feature, &inputs,
                nullptr) == ngx_fixture::success, "DLSS-G evaluation observation changed the SDK result");
          };
          const auto own_frames = [&] { commandless_fg_frame(); evaluate_only(); };
          render_tracked_depth = own_frames;
          settle("DLSSG-commandless-own-Present");
          for (unsigned frame = 0; frame < 6; ++frame) {
            // The tag's copy belongs to the Present after DLSS-G evaluated its
            // frame (R2): the Present before it is an earlier frame's.
            render_tracked_depth = [this] { commandless_fg_frame(); withdraw_supply(); };
            present_frame(); const auto early = inspect();
            if (!frame) log_status("DLSSG-commandless-earlier-Present", early);
            require(early.source.reused_depth,
              "A Present before DLSS-G evaluated a command-less FG tag's frame made that frame's deferred copy");
            render_tracked_depth = [&] { evaluate_only(); supplied(game3d_continuity::tag_copy); };
            present_frame(); const auto own = inspect();
            require(active(own) && !own.source.reused_depth && own.source.frame_generation_input &&
                own.source.current.capture != early.source.current.capture,
              "The Present after DLSS-G evaluated a command-less FG tag's frame did not show its deferred copy");
          }
          render_tracked_depth = own_frames;
          require(reshade_log_number_above("Sunshine Streamline deferred tag copies:", "waited_for_frame=", 0),
            "Presents before a frame's DLSS-G evaluation were not counted as waiting for its Present");
          std::puts("PASS native DLSS-G frame Present: a command-less FG tag's deferred copy waits through a Present before "
            "DLSS-G evaluated its frame and is made at the next one; no FX");
          require(ngx_release(feature) == ngx_fixture::success && ngx_fixture::evaluated > evaluations_before,
            "DLSS-G fixture release failed or its evaluations never ran");
          // Accepted FG tag copies own the viewport again, as before this case.
          render_tracked_depth = [this] { fallback_frame(true, true); };
          settle_route("DLSSG-case-done-FG-tags-own-again", true);
          evidence << "dlssg-evaluation unobserved=SR commandless-ui-tags=exact-batch observed=FG-owned generated=held untagged-ui-tags=dlssg-exact-batch ui-tags-with-commands=tag-copied\n";
          std::puts("PASS native DLSS-G evaluation: DLSSG.Depth without an observed state is refused and counted with SR depth unchanged while the game's command-less HUD-less/Backbuffer tags reach UI detection exactly; in an observed state it owns the FG scope, generated Presents hold it, the command-less FG tag withdraws nothing, once its frame untags the game's UI tags its HUD-less/Backbuffer pair reaches UI detection exactly, FG depth and HUD-less/Backbuffer tags that copy keep precedence per kind, and on DLSS-G's own compute list (its own compute queue) its observed depth owns the FG scope the same way with no readiness loss; no FX");
        }});
    }

    // The same refused FG tags with no SR evaluation (DLSS-G without DLSS
    // SR/RR): a silent scope only lets an API source of the viewport
    // through. With none, enabled FG still holds the queue in mono, so the
    // generic selector never takes real or generated FG presentations.
    void fg_silent_scope_without_api_source() {
      run_script({"silent-scope-without-api-source", 15000, {},
        [&] {
          const auto silent_lines = [&] {
            return reshade_log_count({"Sunshine Streamline frame generation depth scope: silent viewport=0"});
          };
          const auto generic_lines = [&] { return reshade_log_count({"using generic depth fallback"}); };
          const auto silent_before = silent_lines(), generic_before = generic_lines();
          const auto held_frame = [&] {
            present_frame(); const auto s = inspect();
            require(s.source.selected, "A silent FG scope with no API source handed the queue to the generic depth selector");
            return s;
          };
          render_tracked_depth = [this] { fallback_frame(false, false); };
          for (const auto until = clock.now() + 7000; silent_lines() == silent_before && clock.now() < until;) held_frame();
          require(silent_lines() > silent_before, "Refused FG tags without SR did not turn the FG scope silent");
          status mono;
          for (const auto start = clock.now(); clock.now() - start < 1500;) mono = held_frame();
          log_status("SLFG-silent-scope-no-API-source", mono);
          require(!mono.source.ready && generic_lines() == generic_before,
            "A silent FG scope with no API source supplied depth or used the generic depth fallback");
          {
            // The record holds the queue in mono for the FG scope (H), never
            // Generic, with neither API rung delivering. Nothing withdraws
            // the earlier FG copy (an untag cancels only the copy deferred to
            // its frame's Present, R7/S9), so that stale source may still be
            // the newest Streamline one: its rung falls back to the hold, and
            // scene depth is then not considered (inactive).
            using sunshine_game3d::source_slot;
            using sunshine_game3d::source_state;
            require_record("SLFG-silent-scope-no-API-source", source_slot::hold, source_slot::hold, source_state::mono,
              "FG_scope_required");
            require_record("SLFG-silent-scope-no-API-source", source_slot::hold, source_slot::generic, source_state::inactive,
              "API_depth_owner");
            const auto &r = newest_record();
            log_record("SLFG-silent-scope-no-API-source", r);
            for (const auto slot : {source_slot::fg_depth, source_slot::scene_depth})
              require(r[slot].state != source_state::ready && r[slot].state != source_state::held &&
                (r[slot].state == source_state::inactive || r[slot].fallback_to == source_slot::hold),
                "The frame record named an API rung delivering for a silent scope");
          }
          require_records_match_log("SLFG-silent-scope");
          std::puts("PASS native SLFG scope: frames without an FG copy hold its last copy while it is younger than the source age, then let the same viewport's SR depth through without a readiness loss; an accepted FG copy owns the viewport again and SR stays out; with no SR the silent scope stays mono, never generic; no FX");
        }, {}});
    }

    // Use the same public SDK boundary for linear RR depth with no usable
    // camera. The native copy, provider acquisition and GPU moment readback
    // remain production paths; only the game-authored input is synthetic.
    void fg_linear_rr() {
      using namespace sunshine_streamline;
      using center_t = bool (*)(api::effect_runtime *, provider::center_sample *);
      center_t query_center{};
      const float original_center = center_raw;
      sunshine_streamline::extent original_area;
      run_script({"linear-rr-without-camera", 95000,
        [&] {
          configure_fg(false);
          query_center = reinterpret_cast<center_t>(GetProcAddress(
            GetModuleHandleW(L"SunshineSBSTest.addon64"), "SunshineStreamlineTestCenter"));
          require(query_center, "Linear provider fixture lacks passive moment observation");
          original_area = active_area;
          active_area = {0, 0, selected->width, selected->height};
          render_tracked_depth = [this] {
            using namespace sunshine_streamline;
            auto &token = begin_fg_frame("Linear RR SDK did not supply a frame token");
            // This frame has no camera metadata. Publishing malformed matrices
            // instead would intentionally invalidate the observation revision and
            // test a different contract from linear depth without a camera.
            const auto resource = depth_resource();
            // Clear the preceding hardware-depth tag so it cannot hide tag49.
            const abi_v2::resource_tag tags[]{
              {{nullptr, tag_guid, 1}, nullptr, 0, 1, {}},
              {{nullptr, tag_guid, 1}, &resource, 49, 1, active_area}};
            const auto tagged = sl.frame_tag ? sl.frame_tag(token, fg_viewport, tags, 2, reinterpret_cast<void *>(game_native_command)) :
              sl.global_tag(fg_viewport, tags, 2, reinterpret_cast<void *>(game_native_command));
            require(tagged == 0, "Linear RR tag observation changed the SDK result");
            const base_structure *inputs[]{&fg_viewport.base};
            supplied(game3d_continuity::sr_evaluate);
            require(sl.evaluate(1001, token, inputs, 1, reinterpret_cast<void *>(game_native_command)) == 0,
              "Linear RR evaluation changed the SDK result");
          };
        },
        [&] {
          for (const float center_value : {original_center, 0.f, -1.f,
              std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
            const auto preceding = inspect().source.current.sequence;
            center_raw = center_value;
            provider::center_sample sampled;
            status s;
            unsigned consecutive{};
            const auto until = clock.now() + 15000;
            do {
              present_frame(); s = inspect();
              const bool complete = query_center(observed.runtime, &sampled) && sampled.metadata.sequence > preceding &&
                sampled.metadata.resource.native == native(*selected) && !sampled.metadata.projection.supplied &&
                sampled.metadata.projection.encoding == sunshine_scene_depth::depth_encoding::linear_distance &&
                sampled.moments.supplied && sampled.moments.valid &&
                sampled.moments.encoding == sunshine_scene_depth::depth_encoding::linear_distance;
              const bool selected_linear = s.ready() && s.source.selected && s.source.ready && !s.source.reused_depth &&
                s.source.provider == sunshine_scene_depth::provider_kind::streamline &&
                s.source.current.resource == native(*selected) && s.source.current.capture &&
                s.basis == unsigned(sunshine_game3d::automatic_scale_basis::linear_distance) &&
                s.scale_state == unsigned(sunshine_game3d::automatic_scale_state::active) && std::isfinite(s.scale) && s.scale > 0;
              consecutive = complete && selected_linear ? consecutive + 1 : 0;
            } while (consecutive < 8 && clock.now() < until);
            log_status("SL-RR-linear-no-camera", s);
            require(consecutive >= 8, "Linear RR input failed native capture/acquisition/calibration without camera matrices");
            const auto raw = read(selected->resource.p, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            require(raw.size() == size_t(selected->width) * selected->height * sizeof(float),
              "Linear provider source readback has the wrong extent");
            std::uint64_t count{};
            double sum{}, squared{};
            for (size_t offset = 0; offset < raw.size(); offset += sizeof(float)) {
              float distance{}; std::memcpy(&distance, raw.data() + offset, sizeof(distance));
              if (!std::isfinite(distance) || distance <= 0.f) continue;
              const double inverse = 1. / distance;
              ++count; sum += inverse; squared += inverse * inverse;
            }
            const auto &moments = sampled.moments;
            require(moments.count == count && std::abs(moments.sum - sum) <= sum * 2e-5 &&
                std::abs(moments.sum_squares - squared) <= squared * 2e-5,
              "Native provider linear moments included invalid distances or decoded device depth");
            require(count && (std::isfinite(center_value) && center_value > 0.f ?
                count == std::uint64_t(selected->width) * selected->height :
                count < std::uint64_t(selected->width) * selected->height),
              "Linear provider invalid-pixel fixture did not exercise rejection");
            evidence << "linear-no-camera center=" << center_value << " count=" << count << " sum=" << moments.sum
              << " sum_squares=" << moments.sum_squares << " capture=" << sampled.id
              << " sequence=" << sampled.metadata.sequence << '\n';
          }
        },
        [&] {
          center_raw = original_center; active_area = original_area;
          render_tracked_depth = [this] { evaluated_frame(); };
          settle("SL-recovered-after-linear-RR");
          std::puts("PASS native linear RR provider: public tag49 and feature1001, no camera matrix, actual capture/acquire/calibration and reciprocal moments excluding zero/negative/NaN/Inf; no FX");
        }});
    }

    // SR evaluations refused with FG off, here for a depth tag whose extent
    // lies outside its allocation: the provider's status line names the reason
    // and counts them.
    void sl_refused_evaluation() {
      run_script({"refused-sr-evaluation", 30000, {},
        [&] {
          render_tracked_depth = [this] {
            using namespace sunshine_streamline;
            auto &token = begin_fg_frame("Refused SR SDK did not supply a frame token");
            const auto resource = depth_resource();
            const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 0, 1, {0, 0, selected->width + 1, selected->height}};
            const base_structure *inputs[]{&fg_viewport.base, &tag.base};
            require(sl.evaluate(0, token, inputs, 2, reinterpret_cast<void *>(game_native_command)) == 0,
              "Refused SR evaluation changed the SDK result");
          };
          require(reshade_log_number_above("; last_refusal=invalid-extent ", "refusals_since_last_line=", 0, 15000),
            "No status line of the provider named why the SR evaluations gave no depth");
        },
        [&] {
          render_tracked_depth = [this] { evaluated_frame(); };
          settle("SL-recovered-after-refused-SR");
          std::puts("PASS native SL refused SR evaluation: the provider's status line names the reason and counts the refused calls; no FX");
        }});
    }

    // The add-on's FG switch line across a runtime reset (F100 and the fix
    // review's X1, 11-01). A runtime created after another's teardown (a
    // swapchain resize or recreation) takes over its FG mode and its line:
    // a reset with FG on is no switch (until 11-01 the new runtime logged
    // mode=0->1); the reset runtime keeps counting an FG Off's line begun
    // before the reset (until F100 it was dropped, then until the fix review
    // the teardown wrote it, ended=runtime_reset, and nothing counted the
    // Presents after the reset); and an FG On applied right before a reset,
    // with no Present between (one settings apply), logs mode=0->1 on the
    // new runtime (F100's runtime, which started from the options' mode,
    // logged no switch for it). Both again across two resets with no Present
    // between, whose middle runtime never presents (the second fix review
    // of 11-01).
    void fg_runtime_reset() {
      const auto reset_runtime = [&] {
        for (auto &backbuffer : backbuffers) backbuffer.reset();
        checked(swapchain->ResizeBuffers(2, width, height, source_format, 0), "Reset the runtime with ResizeBuffers");
        for (unsigned i = 0; i != 2; ++i) checked(swapchain->GetBuffer(i, IID_PPV_ARGS(backbuffers[i].put())), "Get the reset backbuffer");
      };
      const auto on_lines = [&] { return reshade_log_count({"Sunshine depth FG switch: viewport=", " mode=0->1 "}); };
      run_script({"fg-runtime-reset", 30000,
        [&] {
          active_area = {0, 0, selected->width, selected->height};
          render_tracked_depth = [this] { real_fg_frame(); };
          configure_fg(true);
          settle_route("FG-reset-seed", true);
          // Any switch line of the seed is written within a second.
          for (const auto until = clock.now() + 1200; clock.now() < until;) present_frame();
        },
        [&] {
          const auto before = on_lines();
          // The reset runtime shows FG depth again from a later copy: until
          // then the frame's FG copy is permitted, not owed.
          const auto reset_frame = [this] {
            real_fg_frame(); withdraw_supply(); permitted_supply(game3d_continuity::tag_copy);
          };
          render_tracked_depth = reset_frame;
          reset_runtime();
          for (const auto until = clock.now() + 2000; clock.now() < until;) present_frame();
          require(on_lines() == before, "A runtime reset with FG on logged an FG switch the game never made");
          // FG Off, then a reset inside its line: the reset runtime keeps
          // counting it, to a second after the Off (no depth is drawn).
          const auto off_lines = [&] { return reshade_log_count({"Sunshine depth FG switch: viewport=", " mode=1->0 "}); };
          const auto offs = off_lines();
          render_tracked_depth = {};
          configure_fg(false);
          present_frame(); present_frame();
          reset_runtime();
          for (const auto until = clock.now() + 7000; off_lines() == offs && clock.now() < until;) present_frame();
          const auto off = reshade_log_lines({"Sunshine depth FG switch: viewport=", " mode=1->0 "});
          require(off.size() == offs + 1 && number_after(off.back(), "presents=") > 2,
            "A runtime reset ended the FG Off's switch line: the reset runtime's Presents were not counted");
          // FG On, then a reset before any Present: the new runtime logs
          // the switch from its first Present.
          const auto ons = on_lines();
          configure_fg(true);
          reset_runtime();
          render_tracked_depth = reset_frame;
          for (const auto until = clock.now() + 7000; on_lines() == ons && clock.now() < until;) present_frame();
          require(on_lines() == ons + 1, "An FG On applied right before a runtime reset logged no FG switch");
          // The same across two resets with no Present between (a display
          // settings Apply): the runtime between them never presents and
          // passes the handover on (until the second fix review of 11-01 it
          // handed over its own empty line and options mode, which wrote the
          // Off's line at the second reset, counted to the first, and lost
          // the On's switch).
          const auto offs_twice = off_lines();
          render_tracked_depth = {};
          configure_fg(false);
          present_frame(); present_frame();
          reset_runtime(); reset_runtime();
          for (const auto until = clock.now() + 7000; off_lines() == offs_twice && clock.now() < until;) present_frame();
          const auto off_twice = reshade_log_lines({"Sunshine depth FG switch: viewport=", " mode=1->0 "});
          require(off_twice.size() == offs_twice + 1 && number_after(off_twice.back(), "presents=") > 2,
            "Two runtime resets ended the FG Off's switch line: the last runtime's Presents were not counted");
          const auto ons_twice = on_lines();
          configure_fg(true);
          reset_runtime(); reset_runtime();
          render_tracked_depth = reset_frame;
          for (const auto until = clock.now() + 7000; on_lines() == ons_twice && clock.now() < until;) present_frame();
          require(on_lines() == ons_twice + 1, "An FG On applied right before two runtime resets logged no FG switch");
          // FG off again for the recovery below.
          render_tracked_depth = {};
          configure_fg(false);
          for (const auto until = clock.now() + 1200; clock.now() < until;) present_frame();
        },
        [&] {
          render_tracked_depth = [&] { draw_frame(); permitted_supply(game3d_continuity::generic_boundary | game3d_continuity::sr_evaluate); };
          for (const auto until = clock.now() + 15000; clock.now() < until;) {
            present_frame();
            if (const auto s = inspect(); active(s) && !s.source.reused_depth) break;
          }
          render_tracked_depth = [this] { evaluated_frame(); };
          settle("SL-recovered-after-FG-reset");
          std::puts("PASS native FG switch line across a runtime reset: no switch logged for a runtime created with FG on, an FG Off's line continued over the reset runtime's Presents, and an FG On applied right before a reset logged");
        }});
    }

    // The game renders on a second direct queue and the presenting queue
    // waits for it, as in seven of the eight games of the 10-06 to 10-23
    // logs. SR warms up on the presenting queue and moves to the game's
    // queue, whose copies the presenting queue reads through their
    // copy-outs once complete, before the game's ring resets them (known gap
    // C1 until 10-27): every loss is a violation. Generic starts there, the
    // continuity invariant's known limitation C2 (test_game3d_continuity.h),
    // whose losses the judge records as its row's; a row whose stimulus loses
    // no depth fails the run as a closed gap. Each case recovers on the
    // presenting queue.
    void fg_other_queue() {
      // The game's ring of recordings, each reset only when recorded into
      // again ring frames later (as Streamline's DLSS-G ring is), at least
      // ring_pace_ms apart: a recording retires after the source age, so no
      // copy on it is readable within that age.
      queue_ring<16> game_ring;
      constexpr DWORD ring_pace_ms = 20;
      static_assert(decltype(game_ring)::size * ring_pace_ms > sunshine_freshness::source_age_ms + 50);
      game_ring.create(game.p, D3D12_COMMAND_LIST_TYPE_DIRECT);
      // Engaged, every frame boundary and hitch waits for the ring's executed
      // work (and C3b's wait before each Present: main()); a frame's own work
      // is executed after its pace.
      auto game_watch = clock.watch("game_ring", game_ring);
      // The queue that waits for each game-queue SR submission's ring signal
      // (the presenting queue, as these games' presenting queues do; none in
      // the in-flight cases without that wait).
      ID3D12CommandQueue *game_queue_waiter = queue.p;
      // The clock just before each game-queue SR evaluation, after its
      // pacing (a hitch of ring_pace_ms): the previous frame's copy, captured
      // before that frame's Present and at least ring_pace_ms earlier, has an
      // older capture tick (a real tick's step is shorter; engaged, the copy
      // reads exactly this game time), and this frame's copy no older.
      std::uint64_t game_queue_stamp = 0;
      // FG off: the viewport's SR evaluation with its own depth input, on
      // the presenting queue's list (sr_evaluate) or the game queue's.
      const auto present_queue_sr = [this] {
        auto &token = begin_fg_frame("Present-queue SR did not supply a frame token");
        require(sl.constants(camera_constants(false), token, fg_viewport) == 0, "SR constants changed the SDK result");
        sr_evaluate(token);
      };
      const auto game_queue_sr = [&] {
        using namespace sunshine_streamline;
        clock.hitch(ring_pace_ms);
        game_queue_stamp = clock.now();
        abi_v2::frame_token *token{}; const auto frame = ++fg_frame;
        require(sl.new_token(token, &frame) == 0 && token, "Game-queue SR did not supply a frame token");
        last_token = token;
        require(sl.constants(camera_constants(false), *token, fg_viewport) == 0, "Game-queue SR constants changed the SDK result");
        std::uint64_t native{};
        const auto n = game_ring.open_next(native);
        write_depth_pixels(true, game_ring.lists[n].p);
        const auto resource = depth_resource();
        const abi_v2::resource_tag tag{{nullptr, tag_guid, 1}, &resource, 0, 1, active_area};
        const base_structure *inputs[]{&fg_viewport.base, &tag.base};
        supplied_elsewhere(game3d_continuity::sr_evaluate);
        require(sl.evaluate(0, *token, inputs, 2, reinterpret_cast<void *>(native)) == 0,
          "Game-queue SR evaluation changed the SDK result");
        game_ring.execute(n, game_queue_waiter);
        completes(game3d_continuity::sr_evaluate, game_ring.completion());
      };
      run_script({"sr-other-queue", 30000,
        [&] {
          configure_fg(false);
          active_area = {0, 0, selected->width, selected->height};
          render_tracked_depth = present_queue_sr;
          settle("SR-presenting-queue");
        },
        [&] {
          render_tracked_depth = game_queue_sr;
          for (const auto until = clock.now() + sunshine_freshness::source_age_ms + 600; clock.now() < until;)
            present_frame();
          log_status("SR-game-queue", inspect());
        },
        [&] {
          render_tracked_depth = present_queue_sr;
          settle("SR-presenting-queue-again");
          game_ring.drain();
        }});

      // U-C1 (docs/reshade-sbs.md, Queue order): the game queue's GPU waits
      // for a gate the CPU opens only after the frame's Present returned, so
      // each frame's copy (and its copy-out) is still in flight at that
      // Present. When the presenting queue waits for the game queue's signal
      // after it, the queue-order model orders the Present after the
      // copy-out and the Present shows that frame's copy. With the completion
      // rule alone the Present held an earlier copy (the revert proof). The
      // add-on never waits: the Present's own GPU work waits for the gate.
      //
      // The other forms order nothing (README, Session-level tests,
      // unordered_read): the presenting queue does not wait, or it waits on
      // a handoff fence that the CPU or a third queue of the game's signals
      // to the waited value before the game queue's own signal can run. Each
      // must never show its frame's copy at that frame's Present: the read
      // would run before the copy-out wrote it. unordered_read judges every
      // such in-flight read, and every read the frame record names as
      // ordered, by the script's own calls.
      com_ptr<ID3D12Fence> gate, handoff;
      checked(game->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(gate.put())), "Create the game queue's gate");
      checked(game->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(handoff.put())), "Create the handoff fence");
      com_ptr<ID3D12CommandQueue> third;
      {
        D3D12_COMMAND_QUEUE_DESC desc{}; desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        checked(game->CreateCommandQueue(&desc, IID_PPV_ARGS(third.put())), "Create the game's third queue");
      }
      std::uint64_t gate_value = 0, handoff_value = 0;
      // From here the ring's frame work may wait for gate until after its
      // Present (the in-flight cases): no barrier before that Present waits
      // for it (C3b's wait before the Present skips it; the frame boundary,
      // after the gate opened, does not).
      game_watch = clock.watch("game_ring", game_ring, [&] { return gate->GetCompletedValue() < gate_value; });
      // The late form's own fence (the CPU signal poisons it for good).
      com_ptr<ID3D12Fence> late_handoff;
      checked(game->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(late_handoff.put())), "Create the late handoff fence");
      std::uint64_t late_value = 0;
      bool late_now = false;
      // Their names in the script (script_fence_token).
      const void *const gate_token = script_fence_token(), *const handoff_token = script_fence_token(),
        *const late_token = script_fence_token();
      // late_signaller (O1): the presenting queue waits on a handoff fence
      // that only the game queue signals, after its frame, so each Present
      // reads that frame's copy in flight; after the last Present the CPU
      // signals that fence to the waited value before the game queue's own
      // signal can run (the gate is still closed): a signal first submitted
      // after the read, which no observation at the decision could exclude
      // (R1-late-signaller). unordered_read counts those reads as late, and
      // the next Present must not hold that copy any further: its producer
      // may not have written it when the read ran.
      enum class order_form { waits, no_wait, cpu_signal, second_signaller, late_signaller };
      const auto in_flight = [&](const char *name, order_form form) {
        unsigned in_flight_frames = 0, in_flight_shown = 0;
        run_script({name, 30000,
          [&] {
            configure_fg(false);
            active_area = {0, 0, selected->width, selected->height};
            render_tracked_depth = game_queue_sr;
            for (const auto until = clock.now() + sunshine_freshness::source_age_ms + 600; clock.now() < until;)
              present_frame();
          },
          [&] {
            struct clear_hooks {
              std::function<void()> &after;
              ID3D12CommandQueue *&waiter, *presenting;
              ~clear_hooks() { after = {}; waiter = presenting; }
            } hooks{after_present, game_queue_waiter, queue.p};
            game_queue_waiter = form == order_form::waits ? queue.p : nullptr;
            render_tracked_depth = [&] {
              auto *const game_queue = game_ring.queue.p;
              checked(game_queue->Wait(gate.p, ++gate_value), "Hold the game queue until after its frame's Present");
              script_order.wait(game_queue, gate_token, gate_value);
              game_queue_sr();
              if (form == order_form::late_signaller) {
                checked(game_queue->Signal(late_handoff.p, ++late_value), "Signal the late handoff fence after the game queue's frame");
                script_order.signal(game_queue, late_token, late_value);
                checked(queue->Wait(late_handoff.p, late_value), "Wait for the late handoff fence on the presenting queue");
                script_order.wait(queue.p, late_token, late_value);
                return;
              }
              if (form != order_form::cpu_signal && form != order_form::second_signaller) return;
              checked(game_queue->Signal(handoff.p, ++handoff_value), "Signal the handoff fence after the game queue's frame");
              script_order.signal(game_queue, handoff_token, handoff_value);
              if (form == order_form::cpu_signal) {
                checked(handoff->Signal(handoff_value), "Signal the handoff fence from the CPU");
                script_order.cpu_signal(handoff_token, handoff_value);
              } else {
                checked(third->Signal(handoff.p, handoff_value), "Signal the handoff fence from a third queue");
                script_order.signal(third.p, handoff_token, handoff_value);
              }
              checked(queue->Wait(handoff.p, handoff_value), "Wait for the handoff fence on the presenting queue");
              script_order.wait(queue.p, handoff_token, handoff_value);
            };
            after_present = [&] {
              if (std::exchange(late_now, false)) {
                checked(late_handoff->Signal(late_value), "Signal the late handoff fence from the CPU after the Present");
                script_order.cpu_signal(late_token, late_value);
              }
              checked(gate->Signal(gate_value), "Open the game queue's gate after the Present");
              script_order.cpu_signal(gate_token, gate_value);
            };
            for (unsigned i = 0; i != 12; ++i) {
              late_now = form == order_form::late_signaller && i == 11;
              present_frame();
              ++in_flight_frames;
              const auto &record = newest_record();
              if (record.depth_tick_ms < game_queue_stamp) continue;
              // This frame's copy, gated until after this Present: a read in
              // flight, which only the script's own fences can order.
              ++in_flight_shown;
              script_order.in_flight(script_order.last(queue_order_script::kind::present, queue.p), record.present,
                script_order.last(queue_order_script::kind::execute, game_ring.queue.p));
            }
            log_status(name, inspect());
            std::printf("MEASURE native-provider %s in-flight copies shown=%u of %u\n", name, in_flight_shown, in_flight_frames);
            if (form == order_form::late_signaller) {
              // The first Present after the late conflict, with no new copy:
              // mono, never the last frame's copy held (O1, fail-safe).
              render_tracked_depth = {};
              present_frame();
              const auto &after = newest_record();
              const auto owner = after.depth_owner == sunshine_game3d::source_slot::none ? sunshine_game3d::source_slot::hold : after.depth_owner;
              std::printf("MEASURE native-provider %s after the late signal: owner=%s state=%s reason=%s depth_tick=%llu\n", name,
                sunshine_game3d::name(after.depth_owner), sunshine_game3d::name(after[owner].state), after[owner].reason,
                static_cast<unsigned long long>(after.depth_tick_ms));
              require(!game3d_continuity::shows_depth(after),
                "A Present held a copy read in flight on a fence that a late signal then poisoned (O1: not held any further)");
              // The loss names O1 (until 10-27 the display decision replaced
              // late_conflict with no_retained_depth in the same Present).
              require(reshade_log_contains({"Sunshine depth readiness: lost", "reason=late_conflict"}),
                "The Present that stopped holding a late-conflicted copy did not log reason=late_conflict");
            }
            if (form == order_form::waits || form == order_form::late_signaller) {
              // The first frame may still show the warm-up's copy while the
              // model settles the gate's first sight; every later one shows
              // its own.
              require(in_flight_shown + 1 >= in_flight_frames,
                "A Present ordered after the game queue's copy-out by the game's own fence did not show that frame's copy still in flight");
            } else {
              require(!in_flight_shown, "A Present showed a copy still in flight that no fence of the game orders it after");
            }
          },
          [&] {
            render_tracked_depth = present_queue_sr;
            settle("SR-presenting-queue-after-in-flight");
            game_ring.drain();
          }});
      };
      in_flight("sr-other-queue-in-flight", order_form::waits);
      in_flight("sr-other-queue-in-flight-no-wait", order_form::no_wait);
      in_flight("sr-other-queue-in-flight-cpu-signal", order_form::cpu_signal);
      in_flight("sr-other-queue-in-flight-second-signaller", order_form::second_signaller);
      const auto late_before = script_order.late_reads;
      in_flight("sr-other-queue-in-flight-late-signaller", order_form::late_signaller);
      std::printf("MEASURE native-provider unordered_read judged=%u reads (each ordered by the script's own fences) late=%u\n",
        ordered_reads, script_order.late_reads);
      require(ordered_reads >= 11, "unordered_read judged no in-flight read");
      require(script_order.late_reads > late_before, "unordered_read counted no read that a late signal unordered (R1-late-signaller)");

      // Generic: no API source (FG off, no SDK call past the association
      // window), and one depth-stencil view of the swapchain's size drawn
      // with no boundary but the end of the frame, on the game queue's list
      // or the presenting queue's. Each frame's list first moves it through
      // DEPTH_READ (the previous frame's shading read it) back to
      // DEPTH_WRITE, so the state at the end of the frame is that list's
      // proof, of that list's queue. (A view only its creation proves, D10b,
      // is copied at the end of the frame from either queue.)
      const auto view = target(width, height, 4, 5);
      const auto draw_view = [&](ID3D12GraphicsCommandList *list) {
        transition(list, view->texture.p, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_DEPTH_READ);
        transition(list, view->texture.p, D3D12_RESOURCE_STATE_DEPTH_READ, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        const auto dsv = view->heap->GetCPUDescriptorHandleForHeapStart();
        list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
        list->SetGraphicsRootSignature(root.p);
        list->SetPipelineState(depth32_pipeline.p);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const D3D12_VIEWPORT area{0, 0, float(view->width), float(view->height), 0, 1};
        const D3D12_RECT scissor{0, 0, LONG(view->width), LONG(view->height)};
        list->RSSetViewports(1, &area);
        list->RSSetScissorRects(1, &scissor);
        struct { float w, h; unsigned pattern; } constants{float(view->width), float(view->height), view->pattern};
        list->SetGraphicsRoot32BitConstants(0, 3, &constants, 0);
        for (unsigned i = 0; i < view->draws; ++i) list->DrawInstanced(3, 1, 0, 0);
      };
      const auto generic_ready = [&] {
        const auto &r = newest_record();
        return r.depth_owner == sunshine_game3d::source_slot::generic &&
          r[sunshine_game3d::source_slot::generic].state == sunshine_game3d::source_state::ready;
      };
      const auto settle_generic = [&](const char *label) {
        unsigned consecutive{};
        for (const auto until = clock.now() + 8000; consecutive < 12 && clock.now() < until;) {
          present_frame();
          consecutive = generic_ready() ? consecutive + 1 : 0;
        }
        if (consecutive < 12) log_record(label, newest_record());
        require(consecutive >= 12, "Generic depth of the presenting queue's view did not settle");
      };
      const auto present_queue_view = [&] {
        supplied(game3d_continuity::generic_boundary);
        draw_view(commands.p);
      };
      const auto game_queue_view = [&] {
        std::uint64_t native{};
        const auto n = game_ring.open_next(native);
        supplied(game3d_continuity::generic_boundary, game3d_continuity::limitation::cross_queue_generic);
        draw_view(game_ring.lists[n].p);
        game_ring.execute(n, queue.p);
      };
      // The view starts on the game's queue, so no proof of the presenting
      // queue's precedes it: legal Generic depth that never establishes.
      run_script({"generic-other-queue", 30000,
        [&] {
          render_tracked_depth = {};
          for (const auto until = clock.now() + sunshine_freshness::association_ms + 200; clock.now() < until;)
            present_frame();
        },
        [&] {
          render_tracked_depth = game_queue_view;
          for (const auto until = clock.now() + game3d_continuity::establish_ms + 300; clock.now() < until;)
            present_frame();
          log_record("Generic-game-queue", newest_record());
        },
        [&] {
          render_tracked_depth = present_queue_view;
          settle_generic("Generic-presenting-queue-again");
          render_tracked_depth = {};
          game_ring.drain();
          std::puts("PASS native other-queue sources: SR and Generic depth on the game's own direct queue, judged by the continuity invariant (SR copied out, known gap C2); no FX");
        }});
    }

    void finish() {
      render_tracked_depth = {};
      require_records_match_log("finish");
      require_continuity_rows();
      reshade::unregister_event<reshade::addon_event::reshade_present>(record_present);
      reshade::unregister_event<reshade::addon_event::reset_command_list>(observe_reset);
      no_effects(); require(evidence.good(), "Could not write native provider evidence");
    }
  };
}

// The API contract matrix's runtime layer (test_game3d_api_contract_runtime.cpp)
// includes the fixture alone.
#ifndef SUNSHINE_NATIVE_PROVIDER_FIXTURE_ONLY
int main(int argc, char **argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // --wall-clock (anywhere): never engage the game clock; the run plays real
  // time as before the clock (test_game3d_clock.h).
  sunshine_game3d_fixture::take_wall_clock_option(argc, argv);
  // --recorder-threads N (after the interposer): the capture lock under N
  // recording threads for 60 s (run_contention), instead of the regressions;
  // with --copy-out after it, each Present's depth is copied on another
  // queue, so every frame's submission there makes a copy-out.
  const bool copy_out = argc == 11 && std::string(argv[10]) == "--copy-out";
  const bool contention = (argc == 10 || copy_out) && std::string(argv[8]) == "--recorder-threads";
  if (argc != 5 && argc != 7 && argc != 8 && !contention) {
    std::fputs("usage: test_game3d_native_provider_runtime official.dll bootShaders test.addon64 freshOutput [width height [frame_generation_interposer.dll [--recorder-threads N [--copy-out]]]] [--wall-clock]\n", stderr);
    return 2;
  }
  constexpr unsigned contention_seconds = 60;
  const unsigned recorder_threads = contention ? unsigned(std::stoul(argv[9])) : 0;
  if (contention && (recorder_threads < 1 || recorder_threads > 16)) {
    std::fputs("--recorder-threads takes 1 to 16\n", stderr);
    return 2;
  }
  const auto run_start = sunshine_game3d_fixture::game_clock::wall_now();
  // A hang bound, above the longest run (the FG runs take up to about 140 s,
  // 11-01) and below ctest's 240 s timeout. Until 11-01 it was 150 s, about
  // 11 s above native_provider_continuity's longest run.
  std::thread([contention] {
    Sleep(180000 + (contention ? contention_seconds * 1000 : 0));
    std::fputs("FAIL native provider runtime watchdog\n", stderr); TerminateProcess(GetCurrentProcess(),124);
  }).detach();
  try {
    require(_putenv_s("SUNSHINE_DEPTH3D_EFFECT", "SunshineGame3D") == 0 &&
      _putenv_s("SUNSHINE_GAME3D_AUTOMATIC", "1") == 0 &&
      _putenv_s("SUNSHINE_GAME3D_AUTOMATIC_ACTIONS_TEST", "1") == 0 &&
      _putenv_s("SUNSHINE_DEPTH_GENERIC_ONLY_TEST", "0") == 0,
      "Could not configure explicit native provider fixture");
    width = argc >= 7 ? unsigned(std::stoul(argv[5])) : 1280;
    height = argc >= 7 ? unsigned(std::stoul(argv[6])) : 720;
    require(width >= 640 && width <= 3840 && height >= 360 && height <= 2160 && width%4 == 0 && height%4 == 0,
      "Invalid native provider fixture dimensions");
    const auto directory = fs::absolute(argv[4]);
    require(!fs::exists(directory), "Native provider fixture requires a fresh isolated output directory");
    HMODULE sdk{};
    if (argc >= 8) {
      const auto original = fs::absolute(argv[7]);
      require(fs::is_regular_file(original), "Requested FG metadata fixture DLL is missing");
      fs::create_directories(directory);
      const auto isolated = directory / "sl.interposer.dll";
      fs::copy_file(original, isolated);
      sdk = LoadLibraryW(isolated.c_str());
      require(sdk, "Could not load isolated metadata-only FG SDK");
    }
    const bool public_ui = sunshine_camera_fixture::flag("SUNSHINE_GAME3D_UI_PUBLIC_TAG_TEST");
    require(!public_ui || sdk, "Public UI regression requires the metadata-only SDK argument");
    native_provider_fixture fixture; fixture.runtime_directory = directory;
    fixture.initialize(fs::absolute(argv[1]), fs::absolute(argv[2]), directory, public_ui ? 3 : 2, 0, fs::absolute(argv[3]));
    fixture.load_native(directory);
    // Game time from here (README, native provider fixture): the clock
    // engages once setup is done, 120 s ahead, so every window, hitch and
    // source age below is exact game time. The contention mode measures real
    // contention over 60 s and never engages; the public UI modes stay on
    // the real clock too.
    if (!contention && !public_ui) {
      require(fixture.clock.bind(GetModuleHandleW(L"SunshineSBSTest.addon64")),
        "The test add-on lacks the game clock exports");
      if (fixture.clock.engage()) {
        // C3b (owner decision 11-02): the work a frame executed on a watched
        // ring (DLSS-G's compute ring, the game queue's) completes before that
        // frame's Present, as on a GPU ahead of it, unless a closed fixture
        // gate holds it; otherwise whether the Present reads it completed is
        // GPU timing. The in-flight cases keep their gates.
        auto judge = std::move(fixture.before_present);
        fixture.before_present = [&fixture, judge = std::move(judge)] {
          fixture.clock.wait_rings("before present");
          if (judge) judge();
        };
      }
    }
    // The fixture's per-Present trace (record_present), written at its end.
    game3d_present_trace::out.open(directory / "trace.txt", "native");
    if (contention) {
      require(sdk, "The contention mode needs the FG metadata SDK");
      fixture.run_contention(sdk, recorder_threads, contention_seconds, copy_out);
    } else if (public_ui) fixture.run_automatic_ui_tags(sdk);
    else {
      fixture.run_streamline();
      fixture.run_display_release();
      fixture.run_display_idle_release();
      // The FG runs are near their watchdog: these cases run without FG only.
      if (!sdk) {
        fixture.run_display_failed_copy();
        fixture.run_display_source_gone();
      }
      if (sdk) fixture.run_fg(sdk);
    }
    fixture.finish();
    fixture.clock.report("native-provider");
    game3d_present_trace::out.close();
    // The whole run's capture lock counters (the fixture records, submits
    // and presents on one thread outside the contention mode).
    using stats_t = BOOL (*)(sunshine_streamline::depth_capture::lock_stats::values *, BOOL);
    if (const auto stats = reinterpret_cast<stats_t>(GetProcAddress(GetModuleHandleW(L"SunshineSBSTest.addon64"),
          "SunshineDepthTestCaptureLockStats")); stats && !contention) {
      sunshine_streamline::depth_capture::lock_stats::values values;
      stats(&values, FALSE);
      report_capture_lock("run", values, sunshine_game3d_fixture::game_clock::wall_now() - run_start, run_presents, 0, 0);
    }
    return 0;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL %s\n", error.what()); return 1;
  }
}
#endif
