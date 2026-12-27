// SPDX-License-Identifier: GPL-3.0-only
// The add-on's lifecycle under ReShade, the session-level tests' third kind
// (README, Session-level tests). ReShade unloads its add-ons whenever a game
// destroys its last device and loads them again for the next one; the add-on
// pins its module, so ReShade initializes the same mapped module again
// (docs/reshade-sbs.md, the add-on session). Assassin's Creed Shadows creates
// and destroys a D3D12 device at startup while module discovery and a shader
// compile the add-on had started on pool threads still ran its code: the game
// crashed executing the unmapped add-on or D3DCompiler (fixed by 5148a6da).
//
// One process and one hidden window, with the official runtime, the test
// add-on, the 2.7.30 interposer and the NGX stand-in (the session timelines'
// fixture, test_game3d_session_timeline_runtime.cpp), through these devices:
// 1. a startup device with no queue, swapchain or frame, destroyed while its
//    initialization's pool work (module discovery, held before it can hook
//    anything, and the content sampler's compile) runs;
// 2. the game's first device, through the FX boot and Streamline discovery
//    until Game 3D renders, then destroyed;
// 3. a device of another swapchain size, destroyed while its shader entries
//    compile on the pool;
// 4. a device destroyed while its renderer builds on the pool (the renderer's
//    build hooks delay each step);
// 5. four game devices in turn, each verified by a session timeline, then
//    destroyed with frames in flight: the add-on's copies of the last frames
//    still unobserved, DLSS-G's compute copies whose ring entries were never
//    reset, and a last frame recorded and submitted but never presented,
//    whose command-less FG depth tag and UI tags leave copies deferred to that
//    Present.
// Every device also leaves one held pool callback of the add-on's own code,
// and, as ReShade destroys it, lines queued in the add-on's asynchronous log
// writer.
//
// Each unload must leave the module mapped; the held callback must then
// compile and return, the queued lines must be written in order, the shader
// compiles and renderer builds the add-on started must finish or be released,
// and the device must end: the next native device carries no private data of
// the one before (D3D12 returns an adapter's existing device while anything
// keeps it alive), and no device's native object outlives ReShade's proxy
// (ReShade logs its reference count as inconsistent). Game 3D must render on
// each game device, reloaded after the unloads before it, and each game
// device's session timeline (its continuity invariant and oracle) must render
// Game 3D from API depth, an FG scope's depth and the game's UI pair offered
// to detection. Each game device of item 5 after its second must leave the
// process's handles, threads, GDI and USER objects and private bytes within a
// bound of the one before. After each unload the fixture writes the order in
// which the exporter's owners went (SunshineGame3DTestTeardownOrder,
// game3d_test_teardown.h), which a structure move of the exporter must keep.
// The test add-on's pool and log barrier (SunshineGame3DTestQuiesce,
// game3d_pool_submit.h) must then find all of the add-on's pool work returned
// and its log written. Across the startup device's unload, while its module
// discovery and the held callback are still out, that barrier must give up
// at its 200 ms bound and name both of their pool families.
//
// The game devices of item 5 are the witnesses of the former known gap L1
// (fixed 10-26): a device whose session captured depth outlived the game's
// release of it. ReShade's ID3D12Resource::GetDevice hook returns its device
// proxy with a reference, and the add-on's capture storage and source
// references kept those (8 here), so ReShade never destroyed the device or
// unloaded the add-on, and the game's next D3D12CreateDevice returned the same
// device. The capture owner now keeps no reference to a device, only to its
// resources, and at destroy_device it waits for its queues' GPU work and
// releases everything of the device (depth_capture::release_device). The
// fifth game device is the one whose presenting queue found the
// game-execution table full while the first 8 queues to execute a game list
// kept their entries for good (fixed by ad1f15a6); it must render FG depth.
//
// Usage: reshade_addon_unload_runtime_test official.dll bootShaders
// test.addon64 freshOutput frame_generation_interposer.dll
#define SUNSHINE_SESSION_TIMELINE_FIXTURE_ONLY
// The fixtures define their Windows macros before any standard header.
// clang-format off
#include "test_game3d_session_timeline_runtime.cpp"
// clang-format on
#include "game3d_pool_submit.h"
#include "game3d_test_teardown.h"
#include <psapi.h>
#include <tlhelp32.h>

namespace {
  constexpr wchar_t addon_file[] = L"SunshineSBSTest.addon64";

  // ReShade's interface ID that returns a proxy's original object.
  constexpr GUID unwrapped_object {0x7f2c9a11, 0x3b4e, 0x4d6a, {0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42}};
  // Private data this fixture sets on each native device it creates.
  constexpr GUID device_marker {0x3c9b6d52, 0x8e41, 0x4f0a, {0x9d, 0x27, 0x61, 0xb8, 0x0e, 0x5a, 0xc3, 0x14}};

  // A verified device's timeline: the viewport's SR depth with the game's UI
  // pair, an FG scope's depth tags, DLSS-G's compute evaluations, then SR
  // depth again with the pair on the game's list.
  constexpr char verify_events[] = "30*sr=local,ui=bare; fg=on,tag=present_list,ui=bare; 30*tag=present_list,ui=bare; 10*dlssg=compute,ui=bare; fg=off,sr=local; 30*sr=local,ui=listed";
  // The frames a destroyed game device leaves in flight: SR depth, then FG
  // with DLSS-G's compute evaluations (three ring entries, none reset again),
  // and a last frame that the game records and submits but never presents: a
  // command-less FG depth tag, whose copy is deferred to that Present, the
  // game's command-less UI tags, deferred likewise, its SR evaluation and
  // DLSS-G's compute evaluation.
  constexpr char in_flight_events[] = "20*sr=local,ui=bare; fg=on,dlssg=compute,ui=bare; 5*sr=local,dlssg=compute,ui=bare; tag=present_bare,sr=local,dlssg=compute,ui=bare";
  // The game's one Streamline viewport, which it keeps across its devices as
  // games do. (A new viewport's FG scope shows no depth while an earlier one
  // that used FG is still among the provider's viewports, which the
  // timelines' isolation retires, so the stretches here never change it.)
  constexpr std::uint32_t game_viewport = 4000;
  constexpr unsigned queued_lines = 128;

  // ReShade's destroy_device event, before ReShade unloads its add-ons:
  // queues lines in the add-on's asynchronous writer, so that it is still
  // writing them while the add-on uninitializes.
  struct teardown_probe_t {
    BOOL (*log)(const char *, unsigned) {};
    unsigned (*backlog)(BOOL *) {};
    std::string prefix;
    bool armed {};
    unsigned destroyed {}, backlog_at_destroy {};
  } teardown_probe;

  void probe_destroy_device(api::device *) {
    ++teardown_probe.destroyed;
    if (!teardown_probe.armed) {
      return;
    }
    teardown_probe.armed = false;
    teardown_probe.log(teardown_probe.prefix.c_str(), queued_lines);
    teardown_probe.backlog_at_destroy = teardown_probe.backlog(nullptr);
  }

  // ReShade's init_device event of the startup device, which reaches the
  // fixture's add-on before the test add-on (registered later): holds the
  // test add-on's next pool discovery (SunshineSbsTestHoldDiscovery) before
  // it scans modules or hooks anything. Here the NGX stand-in's exports
  // would otherwise let that discovery hook them within the startup device's
  // lifetime, and a hook pins the add-on as its owner, so the unload would
  // never meet an unpinned add-on whatever AddonInit does. Held, the
  // discovery is certainly in flight at the unload, as in Assassin's Creed
  // Shadows, and only AddonInit's own pin (5148a6da) keeps the add-on mapped.
  struct discovery_gate_t {
    HANDLE entered {}, release {};
    bool armed {}, held {};
  } discovery_gate;

  void hold_discovery(api::device *) {
    if (!std::exchange(discovery_gate.armed, false)) {
      return;
    }
    using hold_t = BOOL (*)(HANDLE, HANDLE);
    const auto addon = GetModuleHandleW(addon_file);
    const auto hold = addon ? reinterpret_cast<hold_t>(GetProcAddress(addon, "SunshineSbsTestHoldDiscovery")) : nullptr;
    discovery_gate.held = hold && hold(discovery_gate.entered, discovery_gate.release);
  }

  // What each Present of a verified device showed, from its frame record and
  // its native render.
  struct present_tally_t {
    BOOL (*last_render)(api::effect_runtime *, sunshine_game3d::test::last_render *) {};
    unsigned presents {}, rendered {}, api_depth {}, fg_depth {}, ui_pair {};
  } present_tally;

  void tally_present(api::effect_runtime *runtime) {
    using sunshine_game3d::source_api;
    using sunshine_game3d::source_slot;
    using sunshine_game3d::source_state;
    ++present_tally.presents;
    sunshine_game3d::frame_record r;
    if (record_history.query && record_history.query(runtime, &r) && r.present) {
      const auto &owner = r[r.depth_owner == source_slot::none ? source_slot::hold : r.depth_owner];
      const bool api_owner = r.depth_owner == source_slot::fg_depth || r.depth_owner == source_slot::scene_depth;
      if (api_owner && (owner.state == source_state::ready || owner.state == source_state::held) && (owner.key.api == source_api::streamline || owner.key.api == source_api::ngx)) {
        ++present_tally.api_depth;
        present_tally.fg_depth += r.depth_owner == source_slot::fg_depth;
      }
      const auto &hudless = r[source_slot::hudless], &backbuffer = r[source_slot::backbuffer];
      present_tally.ui_pair += hudless.state == source_state::ready && backbuffer.state == source_state::ready && hudless.key.api == source_api::streamline;
    }
    sunshine_game3d::test::last_render render;
    if (present_tally.last_render && present_tally.last_render(runtime, &render) && render.rendered && render.parameters.depth_ready) {
      ++present_tally.rendered;
    }
  }

  // The fixture's T1 trace (<output>/trace.txt): one teardown line per
  // unload. A writer of its own (static storage, for its fixed tables), since
  // each session timeline's run opens the shared one for its
  // trace_<label>.txt.
  game3d_present_trace::writer teardown_trace;

  // A teardown event as the fixture writes it (game3d_test_teardown.h).
  std::string teardown_name(const sunshine_game3d::test::teardown::event &event) {
    using sunshine_game3d::test::teardown::step;
    static const char *const steps[] {"none", "publisher_begin", "ui_cleared", "identity_published", "preserved", "unmapped", "publisher_end", "generation", "parked_renderer", "runtime_renderer", "debug_dump", "mapping"};
    static const char *const owners[] {"unowned", "active", "retired", "cached"};
    const auto index = unsigned(event.what);
    std::string out = index < std::size(steps) ? steps[index] : "step" + std::to_string(index);
    if (event.what == step::preserved || event.what == step::generation) {
      out += std::string("(") + (event.detail < std::size(owners) ? owners[event.detail] : "owner?") + ")";
    } else if (event.detail) {
      out += "(" + std::to_string(event.detail) + ")";
    }
    return out;
  }

  // The process's resources at the end of a device.
  struct process_usage {
    DWORD handles {}, threads {}, gdi {}, user {};
    std::uint64_t private_bytes {};

    static process_usage now() {
      process_usage out;
      const auto self = GetCurrentProcess();
      GetProcessHandleCount(self, &out.handles);
      out.gdi = GetGuiResources(self, GR_GDIOBJECTS);
      out.user = GetGuiResources(self, GR_USEROBJECTS);
      PROCESS_MEMORY_COUNTERS_EX memory {};
      memory.cb = sizeof(memory);
      if (GetProcessMemoryInfo(self, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&memory), sizeof(memory))) {
        out.private_bytes = memory.PrivateUsage;
      }
      const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      if (snapshot != INVALID_HANDLE_VALUE) {
        THREADENTRY32 entry {};
        entry.dwSize = sizeof(entry);
        for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
          out.threads += entry.th32OwnerProcessID == GetCurrentProcessId();
        }
        CloseHandle(snapshot);
      }
      return out;
    }

    void print(const char *label) const {
      std::printf("MEASURE addon-lifecycle usage %s handles=%lu threads=%lu gdi=%lu user=%lu private_kib=%llu\n", label, static_cast<unsigned long>(handles), static_cast<unsigned long>(threads), static_cast<unsigned long>(gdi), static_cast<unsigned long>(user), static_cast<unsigned long long>(private_bytes / 1024));
    }

    // Whether later grew beyond the pool's idle threads and allocator slack.
    static bool bounded(const process_usage &earlier, const process_usage &later) {
      const auto within = [](std::uint64_t after, std::uint64_t before, std::uint64_t bound) {
        return after <= before + bound;
      };
      return within(later.handles, earlier.handles, 64) && within(later.threads, earlier.threads, 8) && within(later.gdi, earlier.gdi, 4) && within(later.user, earlier.user, 4);
    }

    static bool grew(const process_usage &earlier, const process_usage &later) {
      return later.private_bytes > earlier.private_bytes + (32ull << 20);
    }
  };

  struct lifecycle_fixture: timeline_fixture {
    // The add-on's module, from the startup device on.
    HMODULE pinned {};
    unsigned registrations {}, unloads {}, devices {}, captured_devices {};
    // The current device's session captured depth.
    bool captured {};
    unsigned (*shader_entries_pending)(unsigned *) {};
    void (*renderer_builds)(unsigned *, unsigned *) {};
    void (*renderer_step_delay)(unsigned) {};
    BOOL (*set_diagnostics)(BOOL) {};
    decltype(&NVSDK_NGX_D3D12_ReleaseFeature) ngx_release {};
    unsigned (*teardown_order)(std::uint64_t *, sunshine_game3d::test::teardown::event *, unsigned, std::uint64_t *) {};
    BOOL (*quiesce)(unsigned, unsigned *) {};
    // The serial of the last teardown event written.
    std::uint64_t teardown_cursor {};

    // -- The add-on across ReShade's unload ---------------------------------

    void require_registered(const char *label) {
      ++registrations;
      if (!pinned) {
        pinned = GetModuleHandleW(addon_file);
      }
      if (reshade_log_count({"Registered add-on \"Sunshine SBS TEST ONLY\""}) == registrations && pinned && GetModuleHandleW(addon_file) == pinned) {
        return;
      }
      throw std::runtime_error(std::string("ReShade did not initialize the same pinned add-on module for the ") + label);
    }

    void require_unloaded(const char *label) {
      ++unloads;
      if (reshade_log_count({"Unloading add-on \"Sunshine SBS TEST ONLY\""}) != unloads || reshade_log_count({"Unregistered add-on \"Sunshine SBS TEST ONLY\""}) != unloads) {
        throw std::runtime_error(std::string("ReShade did not uninitialize and unload the add-on with the ") + label);
      }
      if (GetModuleHandleW(addon_file) != pinned) {
        throw std::runtime_error(std::string("ReShade's unload with the ") + label + " unmapped the add-on; AddonInit must pin the module");
      }
    }

    // The add-on's lifecycle observations and the fixture's adapters, bound
    // once the add-on is loaded; the pinned module keeps them.
    void bind_exports() {
      shader_entries_pending = reinterpret_cast<decltype(shader_entries_pending)>(GetProcAddress(pinned, "SunshineGame3DTestShaderEntriesPending"));
      renderer_builds = reinterpret_cast<decltype(renderer_builds)>(GetProcAddress(pinned, "SunshineGame3DTestRendererBuilds"));
      renderer_step_delay = reinterpret_cast<decltype(renderer_step_delay)>(GetProcAddress(pinned, "SunshineGame3DTestRendererStepDelay"));
      set_diagnostics = reinterpret_cast<decltype(set_diagnostics)>(GetProcAddress(pinned, "SunshineGame3DTestSetDiagnostics"));
      teardown_probe.log = reinterpret_cast<decltype(teardown_probe.log)>(GetProcAddress(pinned, "SunshineSbsTestLog"));
      teardown_probe.backlog = reinterpret_cast<decltype(teardown_probe.backlog)>(GetProcAddress(pinned, "SunshineSbsTestLogBacklog"));
      present_tally.last_render = reinterpret_cast<decltype(present_tally.last_render)>(GetProcAddress(pinned, "SunshineGame3DTestLastRender"));
      ngx_release = reinterpret_cast<decltype(ngx_release)>(GetProcAddress(GetModuleHandleW(nullptr), "NVSDK_NGX_D3D12_ReleaseFeature"));
      teardown_order = reinterpret_cast<decltype(teardown_order)>(GetProcAddress(pinned, "SunshineGame3DTestTeardownOrder"));
      quiesce = reinterpret_cast<decltype(quiesce)>(GetProcAddress(pinned, "SunshineGame3DTestQuiesce"));
      require(shader_entries_pending && renderer_builds && renderer_step_delay && set_diagnostics && teardown_probe.log && teardown_probe.backlog && present_tally.last_render && ngx_release && teardown_order && quiesce, "The test add-on lacks its lifecycle observations, or the fixture its NGX release");
      reshade::register_event<reshade::addon_event::destroy_device>(probe_destroy_device);
      reshade::register_event<reshade::addon_event::reshade_present>(tally_present);
    }

    // One pool callback of the add-on's own code, held until after an
    // unload, then compiling through the add-on's D3DCompiler import.
    struct held_work {
      HANDLE proceed {}, returned {};
      volatile LONG compiled {};
      std::uint64_t released {};
    };

    std::unique_ptr<held_work> hold_pool_work() {
      using hold_t = BOOL (*)(HANDLE, HANDLE, volatile LONG *);
      const auto hold = reinterpret_cast<hold_t>(GetProcAddress(pinned, "SunshineSbsTestHoldPoolWork"));
      auto work = std::make_unique<held_work>();
      work->proceed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      work->returned = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      require(hold && work->proceed && work->returned && hold(work->proceed, work->returned, &work->compiled), "Could not start held pool work in the add-on");
      return work;
    }

    void release_held(held_work &work, const char *label) {
      SetEvent(work.proceed);
      const bool returned = WaitForSingleObject(work.returned, 30000) == WAIT_OBJECT_0;
      const auto compiled = InterlockedCompareExchange(&work.compiled, 0, 0);
      CloseHandle(work.proceed);
      CloseHandle(work.returned);
      if (!returned || compiled != 1) {
        throw std::runtime_error(std::string("The add-on's held pool work did not compile and return after the ") + label + " ended");
      }
      std::printf("MEASURE addon-lifecycle %s end_to_pool_return_ms=%llu\n", label, static_cast<unsigned long long>(GetTickCount64() - work.released));
    }

    // The lines the teardown probe queued, written in order once the add-on
    // was unloaded. Nothing presents meanwhile: no device is alive.
    void require_lines_written(const char *label) {
      const auto last = teardown_probe.prefix + " " + std::to_string(queued_lines) + " of " + std::to_string(queued_lines);
      for (const auto until = GetTickCount64() + 15000; !reshade_log_count({last.c_str()}) && GetTickCount64() < until;) {
        Sleep(5);
      }
      const auto lines = reshade_log_lines({teardown_probe.prefix.c_str()});
      bool ordered = lines.size() == queued_lines;
      for (unsigned i = 0; ordered && i != queued_lines; ++i) {
        ordered = lines[i].find(teardown_probe.prefix + " " + std::to_string(i + 1) + " of ") != std::string::npos;
      }
      std::printf("MEASURE addon-lifecycle %s queued_lines=%u backlog_at_destroy=%u written=%zu\n", label, queued_lines, teardown_probe.backlog_at_destroy, lines.size());
      if (!ordered || !teardown_probe.backlog_at_destroy) {
        throw std::runtime_error(std::string("The add-on's log writer lost, reordered or had already written the lines queued as the ") + label + " was destroyed");
      }
    }

    // The capture owner's line for each destroyed device, written by the
    // add-on's writer after the probe's: everything of the device released
    // (depth_capture::release_device), none kept for unfinished GPU work.
    void require_capture_released(const char *label) {
      const auto lines = [this] {
        return reshade_log_lines({"Sunshine capture: released device"});
      };
      for (const auto until = GetTickCount64() + 15000; lines().size() < unloads && GetTickCount64() < until;) {
        Sleep(5);
      }
      const auto released = lines();
      if (released.size() != unloads || reshade_log_count({"Sunshine capture: kept device"})) {
        throw std::runtime_error(std::string("The capture owner did not release everything of the ") + label + " at its destruction");
      }
      const auto &line = released.back();
      std::printf("MEASURE addon-lifecycle %s capture_release=\"%s\"\n", label, line.substr(line.find("Sunshine capture:")).c_str());
    }

    // The order in which the exporter's owners went since the unload before
    // (SunshineGame3DTestTeardownOrder): the publisher's destructor steps,
    // then its rings, renderers, mailbox and mapping as they were destroyed.
    void write_teardown(const char *label) {
      std::string sequence;
      sunshine_game3d::test::teardown::event events[64] {};
      for (;;) {
        std::uint64_t skipped {};
        const auto count = teardown_order(&teardown_cursor, events, unsigned(std::size(events)), &skipped);
        require(!skipped, "The test add-on's teardown ring overwrote events the fixture had not written");
        for (unsigned i = 0; i != count; ++i) {
          sequence += sequence.empty() ? "" : ",";
          sequence += teardown_name(events[i]);
        }
        if (count < std::size(events)) {
          break;
        }
      }
      std::printf("MEASURE addon-lifecycle %s teardown=%s\n", label, sequence.c_str());
      teardown_trace.teardown(label, sequence.c_str());
    }

    // The pool families named in a missed mask of SunshineGame3DTestQuiesce.
    static std::string family_names(unsigned families) {
      std::string names;
      for (unsigned i = 0; i != unsigned(sunshine_game3d::pool::family::count); ++i) {
        const auto kind = sunshine_game3d::pool::family(i);
        if (families & sunshine_game3d::pool::family_bit(kind)) {
          names += names.empty() ? "" : ",";
          names += sunshine_game3d::pool::family_name(kind);
        }
      }
      return names.empty() ? "none" : names;
    }

    // While pool work is held, the barrier gives up at its 200 ms bound and
    // names every held family.
    void require_quiesce_misses(unsigned held, const char *label) {
      unsigned missed {};
      const auto started = GetTickCount64();
      const bool quiesced = quiesce(200, &missed);
      const auto waited = GetTickCount64() - started;
      std::printf("MEASURE addon-lifecycle %s held_quiesce=%u waited_ms=%llu missed=%s\n", label, unsigned(quiesced), static_cast<unsigned long long>(waited), family_names(missed).c_str());
      if (quiesced || (missed & held) != held) {
        throw std::runtime_error(std::string("With the ") + label + "'s pool work held (" + family_names(held) + "), the test add-on's quiesce barrier " + (quiesced ? "returned quiesced" : "missed only " + family_names(missed)));
      }
    }

    // Once the add-on's work is done, the barrier finds every pool callback
    // returned and the log written.
    void require_quiesced(const char *label) {
      unsigned missed {};
      const auto started = GetTickCount64();
      const bool quiesced = quiesce(10000, &missed);
      std::printf("MEASURE addon-lifecycle %s quiesce_ms=%llu\n", label, static_cast<unsigned long long>(GetTickCount64() - started));
      if (!quiesced) {
        throw std::runtime_error(std::string("After the ") + label + "'s unload the test add-on's pool work or log writer stayed busy for 10 s: " + family_names(missed));
      }
    }

    // After an unload: the teardown order is written, the held pool work
    // completes, the queued lines are written, the capture owner released the
    // device, the shader compiles and renderer builds the add-on started
    // finish or are released, and the quiesce barrier finds the pool and log
    // writer done.
    void after_unload(held_work &work, const char *label) {
      write_teardown(label);
      work.released = GetTickCount64();
      release_held(work, label);
      require_lines_written(label);
      require_capture_released(label);
      unsigned blobs {}, started {}, in_flight {};
      // The largest entry alone compiles for 10 to 25 s on a busy computer.
      for (const auto until = GetTickCount64() + 60000; shader_entries_pending(&blobs) && GetTickCount64() < until;) {
        Sleep(5);
      }
      renderer_builds(&started, &in_flight);
      std::printf("MEASURE addon-lifecycle %s shader_entries_pending=%u blobs=%u renderer_builds=%u in_flight=%u\n", label, shader_entries_pending(nullptr), blobs, started, in_flight);
      require(!shader_entries_pending(nullptr) && !in_flight, "Shader entries or a renderer build the add-on started stayed on the pool after the unload");
      require_quiesced(label);
    }

    // -- The game's devices -------------------------------------------------

    // A new native device carries no marker of an earlier one (D3D12 returns
    // the adapter's existing device while one is alive), then gets its own.
    void mark_device(ID3D12Device *proxy, const char *label) {
      com_ptr<ID3D12Device> native;
      checked(proxy->QueryInterface(unwrapped_object, reinterpret_cast<void **>(native.put())), "Unwrap the game's device");
      unsigned earlier {};
      UINT size = sizeof(earlier);
      const bool marked = SUCCEEDED(native->GetPrivateData(device_marker, &size, &earlier));
      if (marked) {
        char text[200];
        std::snprintf(text, sizeof(text), "The %s is device %u, which survived its destruction: a reference to that native device leaked", label, earlier);
        throw std::runtime_error(text);
      }
      require_registered(label);
      const unsigned id = ++devices;
      checked(native->SetPrivateData(device_marker, sizeof(id), &id), "Mark the game's native device");
    }

    void create_device(const char *label) {
      create_game_device();
      mark_device(game.p, label);
    }

    // The earlier session's records and provider lines; the next session's
    // Presents are numbered and logged anew. Called once the earlier
    // session's lines were written, before the new device's first Present.
    void forget_session_records() {
      record_history.records.clear();
      matched_present = 0;
      matched_lines = provider_lines().size();
    }

    // Game 3D renders on the current device.
    void require_renders(const char *label) {
      const auto awaited = GetTickCount64();
      sunshine_game3d::test::last_render render;
      for (const auto until = awaited + 45000; !(observed.runtime && present_tally.last_render(observed.runtime, &render) && render.sequence && render.rendered) && GetTickCount64() < until;) {
        present_frame();
      }
      if (!render.rendered) {
        throw std::runtime_error(std::string("Native Game 3D never rendered on the ") + label);
      }
      std::printf("MEASURE addon-lifecycle %s first_render_ms=%llu\n", label, static_cast<unsigned long long>(GetTickCount64() - awaited));
    }

    // A game device set up as the first was (load_native, setup): the
    // runtime with no FX, the Diagnostics switch, the camera, depth producer,
    // decoy and UI images, and the other queues; Game 3D renders.
    void game_device(const char *label) {
      create_device(label);
      forget_session_records();
      for (const auto until = GetTickCount64() + 30000; !observed.runtime && GetTickCount64() < until;) {
        step();
      }
      require(observed.runtime != nullptr, "The official runtime did not initialize the game's new device");
      check_unified_addon();
      require(set_diagnostics(diagnostics_off() ? FALSE : TRUE), "Test add-on cannot set the Diagnostics switch");
      initialize_camera();
      create_pipeline();
      create_compute();
      first = target_uav(width / 2, height / 2, 0);
      selected = first.get();
      active_area = {0, 0, selected->width, selected->height};
      decoy = target(width, height, 1, 9);
      set_foreground(window);
      setup_device();
      require_renders(label);
    }

    // A game ends its device: its queues finish, its NGX feature is released,
    // then its objects, swapchain and device go. ReShade destroys the
    // runtime, then the device, and with its last device unloads its
    // add-ons, however much the device's session captured: no other owner
    // references the device (the former L1), and its native object goes with
    // ReShade's proxy.
    void end_device(const char *label) {
      render_tracked_depth = {};
      checked(queue->Signal(completion.p, ++fence_value), "Signal the presenting queue's last work");
      checked(completion->SetEventOnCompletion(fence_value, nullptr), "Wait for the presenting queue");
      game_work.finish();
      dlssg_work.finish();
      if (feature) {
        require(ngx_release(feature) == ngx_fixture::success, "The game's DLSS-G feature release failed");
        feature = nullptr;
      }
      dlssg_inputs = {};
      hudless.reset();
      backbuffer.reset();
      game_work.release();
      dlssg_work.release();
      release_order();
      first.reset();
      second.reset();
      barrier_scratch.reset();
      selected = nullptr;
      decoy.reset();
      scene.reset();
      shadow.reset();
      compute_root.reset();
      compute_pipeline.reset();
      batch_queue.reset();
      root.reset();
      depth32_pipeline.reset();
      depth32s8_pipeline.reset();
      // Left: the device, the presenting queue and the swapchain (each of
      // which holds the device once); any other reference is another owner's.
      game->AddRef();
      const auto others = game->Release() - 3;
      const auto destroyed_before = teardown_probe.destroyed;
      const auto outlived_before = reshade_log_count({"Reference count for ID3D12Device", "is inconsistent"});
      teardown_probe.prefix = std::string("Sunshine lifecycle test: the ") + label + " line";
      teardown_probe.armed = true;
      release_game_device();
      observed.runtime = nullptr;
      game_native_command = 0;
      const bool destroyed = teardown_probe.destroyed > destroyed_before;
      teardown_probe.armed = false;
      std::printf("MEASURE addon-lifecycle %s ended destroyed=%u captured=%u other_device_references=%lu\n", label, unsigned(destroyed), unsigned(captured), static_cast<unsigned long>(others));
      const bool had_captured = std::exchange(captured, false);
      if (!destroyed || others) {
        throw std::runtime_error(std::string("The ") + label + (had_captured ? ", whose session captured depth," : "") + " outlived the game's release: " + std::to_string(others) + " other references to it (the former L1: the add-on's capture storage and sources kept ReShade's device proxy)");
      }
      require_unloaded(label);
      if (reshade_log_count({"Reference count for ID3D12Device", "is inconsistent"}) != outlived_before) {
        throw std::runtime_error(std::string("The ") + label + "'s native device outlived ReShade's proxy: a reference to it, or to an object of it, leaked");
      }
      captured_devices += had_captured;
    }

    // -- Verification and work in flight ------------------------------------

    void end_stretch() {
      script_name = nullptr;
      script_deadline = 0;
      continuity_log.where = "session";
    }

    static timeline_case event_list(const char *text) {
      timeline_case value;
      std::string error;
      require(parse_events(text, value.frames, error), error.c_str());
      return value;
    }

    // A session timeline (its continuity invariant and oracle) whose Presents
    // render Game 3D from API depth, show an FG scope's depth and offer the
    // game's UI pair to detection.
    void verify(const char *label) {
      if (fg_on) {
        // A game applies its options again to its new device.
        set_frame_generation(false);
      }
      captured = true;
      const auto value = event_list(verify_events);
      present_tally = {present_tally.last_render};
      next_viewport = game_viewport;
      const auto outcome = run(value, std::string(label) + "-verify");
      const auto tally = present_tally;
      std::printf("MEASURE addon-lifecycle %s verify frames=%u presents=%u legal=%u shown=%u failures=%zu rendered=%u api_depth=%u fg_depth=%u ui_pair=%u elapsed_ms=%llu", label, outcome.frames, outcome.presents, outcome.legal, outcome.shown, outcome.failures.size(), tally.rendered, tally.api_depth, tally.fg_depth, tally.ui_pair, static_cast<unsigned long long>(outcome.elapsed_ms));
      for (std::size_t r = 0; r != outcome.rows.size(); ++r) {
        if (outcome.rows[r].exercised) {
          std::printf(" %s={supplied=%u violations=%u}", continuity::known_gaps[r].id, outcome.rows[r].exercised, outcome.rows[r].violations);
        }
      }
      std::printf("\n");
      for (std::size_t f = 0; f != outcome.failures.size() && f != 8; ++f) {
        std::printf("MEASURE addon-lifecycle %s failure %s: %s\n", label, outcome.failures[f].kind.c_str(), outcome.failures[f].text.c_str());
      }
      if (!outcome.failures.empty()) {
        throw std::runtime_error(std::string("The ") + label + "'s session timeline failed: " + outcome.failures.front().text);
      }
      if (tally.rendered < 30 || tally.api_depth < 30 || tally.fg_depth < 5 || tally.ui_pair < 5) {
        throw std::runtime_error(std::string("Game 3D did not render the ") + label + "'s API depth, FG depth and UI pair");
      }
      std::printf("PASS addon-lifecycle %s: Game 3D renders API depth, an FG scope's depth and the game's UI pair, judged by a session timeline\n", label);
    }

    // The in-flight frames, then the last frame recorded and submitted with
    // its Present never made.
    void leave_frames_in_flight(const char *label) {
      captured = true;
      const auto value = event_list(in_flight_events);
      begin_run(value, std::string(label) + "-in-flight", game_viewport);
      for (frame = 0; frame + 1 != value.frames.size(); ++frame) {
        run_frame();
      }
      using namespace frame_events;
      const auto &last = value.frames[frame];
      require(of<fg_event>(last, events::fg) == fg_event::keep && !last[events::drs], "The unpresented frame changes no option");
      supply = {};
      decisions.clear();
      polled.clear();
      refusal_serial = last_refusal().serial;
      begin_commands();
      frame_body();
      submit(false);
      end_stretch();
      require(fg_on && deferred_tag, "The oracle names no copy deferred to the unpresented frame's Present");
      std::printf("MEASURE addon-lifecycle %s in-flight frames=%zu presents=%u deferred_tag=1 compute_entries=%u\n", label, value.frames.size(), continuity_log.judge.presents(), dlssg_work.size);
    }
  };

  // -- The phases -------------------------------------------------------------

  // ReShade loads the add-on for a startup device with no queue, swapchain or
  // frame and unloads it with that device, while its initialization's module
  // discovery (held before it can hook anything) and one held callback still
  // run.
  void startup_device(lifecycle_fixture &fixture) {
    const auto create = reinterpret_cast<decltype(&D3D12CreateDevice)>(GetProcAddress(fixture.runtime_module, "D3D12CreateDevice"));
    require(create, "Official runtime lacks the D3D12 proxy export");
    require(!GetModuleHandleW(addon_file), "The add-on was loaded before any device existed");
    discovery_gate.entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    discovery_gate.release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    require(discovery_gate.entered && discovery_gate.release, "Could not create the discovery gate's events");
    discovery_gate.armed = true;
    reshade::register_event<reshade::addon_event::init_device>(hold_discovery);
    std::unique_ptr<lifecycle_fixture::held_work> work;
    {
      com_ptr<ID3D12Device> device;
      checked(create(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device.put())), "Create the short-lived startup device");
      reshade::unregister_event<reshade::addon_event::init_device>(hold_discovery);
      require(discovery_gate.held, "The test add-on lacks its discovery gate, or ReShade initialized it for the startup device before the fixture");
      // Its initialization started the add-on's module discovery on the pool
      // (on_init_device), held before it scans; the content sampler's compile
      // is on the pool too, and this callback is held until after the unload.
      require(WaitForSingleObject(discovery_gate.entered, 10000) == WAIT_OBJECT_0, "The startup device's initialization started no module discovery on the pool");
      fixture.mark_device(device.p, "startup device");
      fixture.bind_exports();
      work = fixture.hold_pool_work();
      teardown_probe.prefix = "Sunshine lifecycle test: the startup device line";
      teardown_probe.armed = true;
    }
    require(!teardown_probe.armed, "ReShade did not destroy the startup device with its last reference");
    // Unpinned, the module is gone and the held discovery would resume in
    // unmapped code: it stays held, and the run fails here.
    fixture.require_unloaded("startup device");
    // Both held callbacks are the add-on's pool work still out.
    using sunshine_game3d::pool::family;
    using sunshine_game3d::pool::family_bit;
    fixture.require_quiesce_misses(family_bit(family::ngx_discover) | family_bit(family::test_held), "startup device");
    SetEvent(discovery_gate.release);
    fixture.after_unload(*work, "startup device");
    CloseHandle(discovery_gate.entered);
    CloseHandle(discovery_gate.release);
    std::puts("PASS the add-on stays mapped across ReShade's unload with its startup device, its held pool compile completes, and the quiesce barrier names the held pool work, then finds it done");
  }

  // A device presented until pending holds, then destroyed with that work in
  // flight; nothing of the game's session is set up on it.
  template<class Pending>
  void brief_device(lifecycle_fixture &fixture, const char *label, const Pending &pending) {
    fixture.create_device(label);
    unsigned presents {};
    for (const auto until = GetTickCount64() + 30000; !(observed.runtime && pending()) && GetTickCount64() < until; ++presents) {
      fixture.step();
    }
    require(pending(), (std::string("The ") + label + " never had its work in flight").c_str());
    std::printf("MEASURE addon-lifecycle %s presents_before_destruction=%u\n", label, presents);
    auto work = fixture.hold_pool_work();
    fixture.end_device(label);
    fixture.after_unload(*work, label);
  }
}  // namespace

int main(int argc, char **argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc != 6) {
    std::fputs("usage: reshade_addon_unload_runtime_test <ReShade64.dll> <bootShaders> <SunshineSBSTest.addon64> <fresh-output-directory> <frame_generation_interposer.dll>\n", stderr);
    return 2;
  }
  std::thread([] {
    Sleep(170000);
    std::fputs("FAIL add-on lifecycle runtime watchdog\n", stderr);
    TerminateProcess(GetCurrentProcess(), 124);
  }).detach();
  try {
    select_native_boot();
    require(_putenv_s("SUNSHINE_DEPTH_GENERIC_ONLY_TEST", "0") == 0, "Could not configure the lifecycle runtime");
    width = 1280;
    height = 720;
    const auto directory = fs::absolute(argv[4]);
    require(!fs::exists(directory), "The add-on lifecycle fixture requires a fresh isolated output directory");
    fs::create_directories(directory / "local-app-data");
    // The add-on's per-user shader store, fresh: each swapchain size compiles.
    require(SetEnvironmentVariableW(L"LOCALAPPDATA", (directory / "local-app-data").c_str()), "Could not isolate the add-on's shader store");
    const auto interposer = fs::absolute(argv[5]);
    require(fs::is_regular_file(interposer), "The 2.7.30 interposer DLL is missing");
    const auto isolated = directory / "sl.interposer.dll";
    fs::copy_file(interposer, isolated);
    const auto sdk = LoadLibraryW(isolated.c_str());
    require(sdk, "Could not load the isolated interposer");
    lifecycle_fixture fixture;
    fixture.runtime_directory = directory;
    // Written when the fixture ends.
    teardown_trace.open(directory / "trace.txt", "native");
    fixture.before_game_device = [&] {
      startup_device(fixture);
    };
    fixture.initialize(fs::absolute(argv[1]), fs::absolute(argv[2]), directory, 2, 0, fs::absolute(argv[3]));
    fixture.mark_device(fixture.game.p, "first game device");
    fixture.load_native(directory);
    fixture.setup(sdk);

    struct foreground_scope {
      lifecycle_fixture &fixture;

      ~foreground_scope() {
        fixture.set_foreground(nullptr);
      }
    } foreground {fixture};

    // The first game device: the FX boot and Streamline discovery, until
    // Game 3D renders (no depth yet).
    fixture.require_renders("first game device");
    {
      // Its renderer compiled into the empty store for seconds, which the
      // game's Streamline calls must not wait for.
      const auto lines = fixture.reshade_log_lines({"Sunshine"});
      const auto first = [&lines](const char *text) {
        return std::find_if(lines.begin(), lines.end(), [text](const std::string &line) {
          return line.find(text) != std::string::npos;
        });
      };
      require(first("Sunshine Streamline: observing 2.x") < first("add-on GPU renderer ready"), "The Streamline hooks were installed only once the renderer was ready");
    }
    {
      auto work = fixture.hold_pool_work();
      fixture.end_device("first game device");
      fixture.after_unload(*work, "first game device");
    }
    process_usage::now().print("after-first-game-device");
    // Another swapchain size: its shader entries compile on the pool.
    width = 960;
    height = 540;
    brief_device(fixture, "compiling device", [&] {
      return fixture.shader_entries_pending(nullptr) != 0;
    });
    width = 1280;
    height = 720;
    // The game's size, compiled: its renderer builds on the pool, each step
    // delayed so that the device ends mid-build.
    {
      fixture.renderer_step_delay(40);
      unsigned started {}, in_flight {};
      fixture.renderer_builds(&started, nullptr);
      const auto before = started;
      brief_device(fixture, "building device", [&] {
        fixture.renderer_builds(&started, &in_flight);
        return started > before && in_flight != 0;
      });
      fixture.renderer_step_delay(0);
    }
    process_usage::now().print("after-building-device");
    // Game devices verified, then ended with frames in flight. Each is
    // destroyed with what its session captured (the former L1), the add-on
    // unloaded and loaded again for the next, a new device: each further
    // cycle must leave the process within a bound of the one before. The
    // fifth game device is the one whose presenting queue found the
    // game-execution table full before ad1f15a6.
    const char *const sessions[] {"second game device", "third game device", "fourth game device", "fifth game device"};
    process_usage ended[std::size(sessions)];
    for (std::size_t i = 0; i != std::size(sessions); ++i) {
      fixture.game_device(sessions[i]);
      fixture.verify(sessions[i]);
      fixture.leave_frames_in_flight(sessions[i]);
      auto work = fixture.hold_pool_work();
      fixture.end_device(sessions[i]);
      fixture.after_unload(*work, sessions[i]);
      ended[i] = process_usage::now();
      ended[i].print(sessions[i]);
    }
    // Driver and compiler heaps add or return about 200 MiB once, at a cycle
    // that varies: private memory is a leak only when every further cycle grows.
    bool leaked = true;
    for (std::size_t i = 2; i != std::size(sessions); ++i) {
      leaked = leaked && process_usage::grew(ended[i - 1], ended[i]);
      if (!process_usage::bounded(ended[i - 1], ended[i])) {
        throw std::runtime_error(std::string("The ") + sessions[i] + "'s further cycle left handles, threads, GDI or USER objects beyond the bound of the cycle before");
      }
    }
    require(!leaked, "Every further device cycle left more private memory");
    require(fixture.captured_devices == std::size(sessions), "A game device's session captured nothing");
    reshade::unregister_event<reshade::addon_event::reshade_present>(tally_present);
    reshade::unregister_event<reshade::addon_event::destroy_device>(probe_destroy_device);
    reshade::unregister_event<reshade::addon_event::reshade_present>(record_present);
    reshade::unregister_event<reshade::addon_event::reset_command_list>(observe_reset);
    teardown_trace.close();
    std::printf("PASS add-on lifecycle: %u unloads in one process, each leaving the module mapped, its pool work and log lines complete, the capture owner's objects of its device released and its device ended, Game 3D rendering on each game device after its reload; %u game devices rendering depth, FG depth and UI, each destroyed with its captures in flight and the next a new device\n", fixture.unloads, fixture.captured_devices);
    return 0;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
  }
}
