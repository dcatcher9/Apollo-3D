// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "queue_order.h"

#include <Windows.h>
#include <cstddef>
#include <cstdint>

struct D3D12_RESOURCE_BARRIER;
struct ID3D12CommandQueue;
struct ID3D12Fence;
struct ID3D12Resource;

namespace sunshine_streamline::native_observer {
  struct command_identity {
    std::uint64_t native_command{}, recording_cookie{};
    // The execution hook's verdict (cover, after the native call; false where
    // it judged nothing): whether the barrier hooks saw every barrier the
    // executed recording made through the table its list dispatches through
    // now (states_dispatch: hooked, or patched with a stamp older than that
    // recording); for a list without a recording cookie, whether installed
    // module hooks cover its table. The capture owner's executed-list proof
    // takes it as is (no second read of the list's table).
    bool covered{};
  };
  // One texture barrier of an enhanced Barrier call: the texture, its layout
  // afterwards (D3D12_BARRIER_LAYOUT) and whether the barrier's subresource
  // range includes subresource 0 (mip 0, array slice 0, plane 0), with its
  // access afterwards and both sync scopes (raw D3D12_BARRIER_ACCESS/SYNC).
  // A SyncAfter of SPLIT begins a split barrier; a SyncBefore of SPLIT ends it.
  // discards: the barrier leaves the content undefined (LayoutBefore
  // UNDEFINED or D3D12_TEXTURE_BARRIER_FLAG_DISCARD; MS Learn, Enhanced
  // Barriers).
  struct enhanced_texture {
    ID3D12Resource *resource{};
    std::uint32_t layout_after{};
    bool first_subresource{};
    std::uint32_t access_after{}, sync_before{}, sync_after{};
    bool discards{};
  };
  struct callbacks {
    // All callbacks are synchronous. Neither arrays nor native objects are
    // retained. Barrier fields are the exact native type/flags/state/subresource.
    void (*barriers)(std::uint64_t command, std::uint64_t cookie, unsigned count, const D3D12_RESOURCE_BARRIER *values){};
    // Identities are frozen BEFORE ExecuteCommandLists; notification occurs only
    // AFTER its native original returns. No GPU completion is implied.
    void (*submitted)(std::uint64_t queue, unsigned count, const command_identity *commands){};
    // Hook coverage changed, an input could not be snapshotted, or discovery failed.
    // Owner must invalidate evidence without freeing in-flight GPU resources.
    void (*invalidated)(){};
    // Texture barriers of an enhanced (CommandList7) Barrier call, after the
    // native call; global and buffer barriers change no texture state and are
    // not reported.
    void (*enhanced_textures)(std::uint64_t command, std::uint64_t cookie, unsigned count, const enhanced_texture *textures){};
    // Called at native operation entry, before forwarding, only for an object
    // without a recording cookie. The owner may authenticate a new recording;
    // post-call evidence freezes its returned identity across any later Reset.
    void (*associate_recording)(std::uint64_t command, std::uint64_t *cookie){};
  };
  struct counters {
    std::uint64_t calls{}, observed{}, unreadable{}, dropped{}, targets{}, installed{}, rejected{}, nested{}, suppressed{};
    // Overflow now means snapshot allocation/size failure, never exceeding
    // the inline fast path. Valid large batches are observed in full.
    std::uint64_t barrier_overflow{}, submission_overflow{}, discovery_contention{};
    // Hooks written into lists' own (object-owned) method tables at their
    // execution (see states_dispatch). A runtime that keeps such a table
    // across Reset needs one per list; one that rebuilds it at each Reset
    // needs one per execution.
    std::uint64_t written{};
  };

  // Owner serializes install_pending calls. Initialize only while owner
  // callbacks are quiescent; callback
  // code must remain loaded. Shutdown is nonblocking and leaves retained hooks
  // and callback pointers intact: an already entered callback may still finish.
  void initialize(callbacks value);
  void set_active(bool value);
  void shutdown();
  // A second owner's view of submissions (the offscreen UI layer's cross-queue
  // fence, game3d_ui_layer.h): called like callbacks::submitted, after the
  // native ExecuteCommandLists returns and under the same suppression, while
  // the capture owner keeps the observer active. Its failures are its own: a
  // listener never invalidates the capture owner's evidence. Null removes it;
  // an already entered call may still finish.
  using submission_listener = void (*)(std::uint64_t queue, unsigned count, const command_identity *commands) noexcept;
  void set_submission_listener(submission_listener value);
  // Live IUnknown objects only. Discovery first requires QueryInterface for the
  // exact graphics-command-list/queue interface and uses the returned pointer;
  // unrelated interfaces are rejected before reading any D3D12 method offsets.
  // Discovery retains module-owned vtable slots and their original code. It
  // never installs hooks from a lifecycle callback. Each method has at most
  // eight hooks (module slots and object-owned dispatch together). Deferred
  // installation replaces only the exact
  // authenticated slot; shared code used by other interfaces is untouched. Optional CL4/CL7
  // methods are discovered only through successful QueryInterface; readiness
  // requires coverage of every interface supported by the live object. Only
  // ResourceBarrier and (CL7) enhanced Barrier are hooked on command lists:
  // their lifecycle comes from ReShade's events. A list whose method table
  // lies outside every module image (a runtime's per-object table) is neither
  // discovered nor refused here: the execution hook covers it where the table
  // is the list's own (dispatch).
  // Every executed list a recording cookie names is also observed by the
  // execution hook: a runtime can move a list to another module table
  // mid-recording (D3D12Core 10.0.26300 after a suspending render pass).
  void observe_command(std::uint64_t command);
  void observe_queue(std::uint64_t queue);
  // Also delivers an invalidation that a coverage change raised inside a
  // suppressed callback (where notifications are suppressed).
  bool install_pending();
  // How the list's barrier methods (ResourceBarrier and, where its object
  // supports CommandList7, Barrier) dispatch, read from the slots of its
  // current method table, never waiting for a lock:
  // - hooked: each slot is a module-table slot the observer registered and
  //   installed, and still holds that hook (a registered slot that lost its
  //   hook is retired for good, as before);
  // - patched: at least one slot lies in the list's own table (a table
  //   inside the list object, within its first 64 KiB: D3D12Core 1.619's at
  //   object+0x5c8, which no other list shares) and holds one of the
  //   observer's installed hooks, the others hooked or patched. The
  //   execution hook writes the hook into such a table (an executed list a
  //   recording cookie names), then stamps the list with its recording
  //   cookie read after the write (after): a recording whose cookie is
  //   greater began after the write, so every barrier it records reaches the
  //   hook. A patched list without that stamp is none;
  // - none: any slot dispatches elsewhere, or lies in a table outside every
  //   module image that is not the list's own (one several lists may share,
  //   such as a hooking library's shadow table: one list's stamp cannot speak
  //   for a write another list's execution made there).
  // A call reads the table as it is at that moment: the capture owner reads
  // it at each lifecycle event of a recording (one that dispatched past the
  // hooks at any of them is not observed, whatever table it executes from)
  // and at a decision on the recording. Live objects only (a list the caller
  // holds a reference to): its methods are called directly.
  enum class dispatch : std::uint8_t { none, hooked, patched };
  struct states_dispatch {
    dispatch kind{dispatch::none};
    std::uint64_t after{};
  };
  states_dispatch states_coverage(std::uint64_t command);
  // states_coverage(command).kind == dispatch::hooked.
  bool states_ready(std::uint64_t command);
  // Whether any list of the process may have recorded an enhanced barrier
  // (ID3D12GraphicsCommandList7::Barrier) since the add-on loaded: the UI
  // layer's clear-boundary copy of a simultaneous-access target on a list the
  // hooks did not observe needs none (copy_state::clear_copy, the contract
  // matrix's D12: legacy and enhanced barriers on one texture within one
  // ExecuteCommandLists need the enhanced accesses flushed first).
  // - used: a Barrier call entered one of the observer's Barrier hooks (any
  //   barrier group; the add-on's own and a suppressed or inactive call too);
  // - unknown: the observer is not active, or the execution hook ran a list
  //   whose recording its barrier hooks may have missed part of: a list with
  //   a recording cookie whose barrier slots held no hook of the observer's
  //   when that recording began (its own table before the hook was written
  //   into it, or a table first seen at that execution), one without a cookie
  //   whose table no installed module hook covers, or an executed object that
  //   is no graphics list; or the capture owner found a closed recording that
  //   dispatched past the hooks at one of its lifecycle events
  //   (note_dispatch_gap); once found, it stays unknown;
  // - unused: neither.
  // Calls a recording made before the hooks covering its module table were
  // installed (one straddling the installation), and calls of lists no
  // execution hook ran, are not seen.
  enum class enhanced_use : std::uint8_t { unused, used, unknown };
  enhanced_use enhanced_barrier_use();
  // A recording that dispatched past the barrier hooks at one of its
  // lifecycle events (the capture owner's dispatch gap): enhanced_barrier_use
  // is unknown from then on.
  void note_dispatch_gap();
  bool queue_ready(std::uint64_t queue);
  // Whether an ExecuteCommandLists hook is installed, so that the capture
  // owner sees the submissions of a copy recorded from now on.
  bool submissions_observed();
  counters counts();
  // The first list judged uncovered (note_uncovered) of each class of method
  // table (each module table; every object-owned table is one class), at most
  // 8 per process: its table (in a module image or not, and its offset from
  // the object) and where its barrier slots dispatch. note_uncovered only
  // reads memory (no loader call, so callers may hold their locks);
  // coverage_line formats one pending report (module names), else, at most
  // every 10 s while it changes, the count of hooks written into lists' own
  // tables (counters::written); it never waits.
  void note_uncovered(std::uint64_t command);
  bool coverage_line(std::uint64_t now_ms, char *out, std::size_t size);

  // Live ID3D12Object-compatible COM objects only. The private-data GUID is local
  // to this addon. Proxies that forward Get/SetPrivateData share the native cookie.
  // Zero means unassociated; owner supplies a unique nonzero recording cookie.
  bool set_recording_cookie(std::uint64_t command, std::uint64_t cookie);
  std::uint64_t get_recording_cookie(std::uint64_t command);
  // Exact absence only. Malformed private data and driver errors are not a new
  // recording and must never permit lazy identity creation.
  bool recording_cookie_absent(std::uint64_t command);

  // Queue order (Step 4; docs/reshade-sbs.md, Queue order). The observer
  // also hooks ID3D12CommandQueue::Signal and ::Wait (discovered with
  // ExecuteCommandLists by observe_queue) and ID3D12Fence::Signal (discovered
  // at a fence's first sight in one of those), and gives each hooked
  // Execute/Signal/Wait call on a tracked queue a ticket. Signals are logged
  // before they are forwarded, waits after they returned success; the
  // queue_order.h model judges, the host never waits for a queue and never
  // adds a GPU Wait. Its slots are a separate invalidation family: their
  // coverage changes reset the order model only, never the capture owner's
  // evidence.
  using position = sunshine_queue_order::position;
  // QueueFenceOrder (default on). Off: no order slot is discovered,
  // ExecuteCommandLists takes no ticket and every verdict is disabled.
  void set_queue_order(bool enabled);
  bool queue_order_enabled();
  // The position of the latest positioned ExecuteCommandLists this thread
  // made: the game's inside its submitted callback, the add-on's own right
  // after its suppressed call returned. Empty without a ticket.
  position last_execute_position();
  // Whether every call submitted on reader (a live native queue the caller
  // holds a reference to) from now on is ordered after producer.
  sunshine_queue_order::verdict queue_ordered(std::uint64_t reader, position producer);
  // A read of tag (a capture id) that relies on an ordered verdict
  // (late_conflict). False: the read does not stand and must not be made
  // (a fence of its verdict was poisoned or forgotten since, or the order
  // lock was busy, so it could not be protected). Never waits for the lock.
  bool queue_order_rely(const sunshine_queue_order::verdict &value, std::uint64_t tag);
  // O1: whether a read of tag relied on a fence that a late conflict
  // poisoned since; its presentation copy is then not held any further.
  // Never waits: while another thread holds the order lock, the last answer
  // for tag (a conflict logged during that hold is seen at the next call).
  bool queue_order_conflicted(std::uint64_t tag);
  // A released device (its native ID3D12Device pointer): its records go.
  void queue_order_forget_device(std::uint64_t device);
  struct queue_order_status {
    bool enabled{};
    unsigned signal_hooks{}, wait_hooks{}, fence_signal_hooks{}, pending{};
    sunshine_queue_order::counts model{};
    std::uint64_t ordered{}, resets{}, cpu_unhooked{};
    // A call that may not wait (an Execute, or one the observer does not
    // log) found the order lock held where its queue needed a new record:
    // it took no ticket. Also a verdict, a rely or a conflict check on the
    // present thread that found it held (refused, not made, last answer).
    std::uint64_t contention{};
    // ReShade's Signals of its own fences (own_flush_scope), not logged.
    std::uint64_t own_signals{};
    // The order lock was held: model is empty (the status line waits).
    bool busy{};
    std::uint64_t refused[static_cast<unsigned>(sunshine_queue_order::refusal::count)]{};
  };
  queue_order_status queue_order_counts();
  // The second-signaller diagnostic (docs/reshade-sbs.md, Queue order): the
  // next pending report of a queue whose Signal poisoned a fence as its
  // second signaller ("Sunshine 3D queue order: second signaller ...": both
  // queues' cookies and types, the second one's calling modules). Each queue
  // is reported once, at most 8 per process; false when none is pending or
  // the report lock is held (never waits).
  bool queue_order_signaller_line(char *out, std::size_t size);
  // The add-on's own Signal of a fence of its own that no game queue waits
  // on (design finding 8): suppressed, so the order hooks never log it as
  // the game's and it never waits on the order lock. Every such add-on
  // Signal goes through here.
  HRESULT signal_own(ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 value);
  // Around every flush of ReShade's immediate list the add-on makes
  // (flush_immediate_command_list): ReShade then Signals fences of its own
  // (its list's and its query heaps'), which no game queue waits on. Those
  // are marked as ReShade's and never logged as the game's, so they never
  // wait on the order lock, here or wherever ReShade signals them later
  // (its own flush at the end of a Present). The flush's Execute stays the
  // observer's to see.
  class own_flush_scope {
  public:
    own_flush_scope();
    ~own_flush_scope();
    own_flush_scope(const own_flush_scope &) = delete;
    own_flush_scope &operator=(const own_flush_scope &) = delete;
  };
  // The native methods the observer hooks, as pinned by the hook-set test.
  struct hooked_method {
    const char *interface_name, *method;
    unsigned slot;
  };
  const hooked_method *hooked_methods(unsigned &count);

  // Callbacks automatically suppress nested observer notifications. Use this
  // scope around capture-issued native work outside a callback as well.
  class suppression_scope {
  public:
    suppression_scope();
    ~suppression_scope();
    suppression_scope(const suppression_scope &) = delete;
    suppression_scope &operator=(const suppression_scope &) = delete;
  };

#ifdef SUNSHINE_STREAMLINE_NATIVE_OBSERVER_TEST
  // Fixture only: callbacks are quiescent. Restore only still-owned vtable
  // slots, preserving any third-party replacements, then release the banks.
  void reset_after_hooks_removed();
  // Vtable slot addresses read so far (a checked read each).
  std::uint64_t slot_reads_for_testing();
  // Forgets enhanced_barrier_use's evidence (a Barrier call seen, a list
  // whose recording the hooks may have missed), as a fresh session's.
  void forget_enhanced_barrier_use();
  // A real D3D12 list's own table a fixture placed outside the list object
  // (it cannot place one inside a runtime's object): taken as that list's
  // own, as one inside it would be. Null forgets it.
  void own_table_for_testing(std::uint64_t object, const void *table);
#endif
}
