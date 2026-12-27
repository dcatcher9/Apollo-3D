// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <windows.h>
#include <reshade.hpp>
#include "streamline_native_observer.h"
#include <array>
#include <cstdint>
#include <vector>

// Offscreen UI layers. HDR pipelines (Frostbite; Unreal's HDR UI composite; The
// Witcher 3 Remastered) draw UI into a color target at the output resolution
// that is cleared to transparent black each frame and composited in the final
// pass. Its alpha is a per-pixel UI mask that no vendor API exposes, including
// when Streamline's UI buffers are absent (The Witcher 3 tags them only while
// frame generation is on).
//
// Live tracking: while the layer is wanted (UI detection asked for it within
// the last second, or a Dump 3D is armed), every qualifying clear is observed
// (ClearRenderTargetView, or on D3D12 a render pass whose render target
// begins with a CLEAR, observed before the native BeginRenderPass);
// otherwise a clear returns before any lookup or lock, and Presents skip the
// output bookkeeping. A target cleared whole (no rectangles, or one covering
// the target) in at least confirm_clears frames with gaps under
// max_clear_gap_ms is a confirmed layer; of
// several, the one cleared last in the frame (UI draws last) is active. The
// active layer is copied just before the first clear after each Present: D3D12
// requires RENDER_TARGET for a clear, so the state is known, and the copy holds
// the previous frame's UI: the frame the previous Present showed, which the
// Present count since the copy names (presents_since_copy). UI detection
// receives the newest offered copy as the
// offscreen UI layer candidate, in a slot of its own beside any tagged
// UIColorAndAlpha (UI framework E1, candidate bit 0x40 at t7). It decides only
// once accepted by its own evidence (A1) and only in a frame where it is valid
// (V1): at most 1% of pixels out of range, those above the premultiplied bound
// (RGB above twice their alpha) included, unless they lie on at most 5% of the
// frame and the layer's opaque pixels outnumber them, as beside a glow strip.
// The same cleared target can hold a scene image
// instead (Stellar Blade in SDR: color nearly everywhere, alpha nowhere); such
// a copy is V1-invalid, so it neither decides nor blocks another candidate
// (see docs/reshade-sbs.md, UI decision framework).
//
// Dump census: while a Dump 3D is armed, qualifying clears are also recorded and
// copied as diagnostic artifacts. A census copy follows the live copies' queue
// order (copy_order below) and the dump reads it only with CPU proof that its
// write completed before the dump's reads (census_verdict); the dump defers
// for that proof for at most census_wait_ms, never with a GPU wait, and omits
// a copy that has none.
//
// Queue order: each live copy remembers the queue that executed the list
// carrying it. ReShade reports a D3D12 execution before the native
// ExecuteCommandLists, so while the add-on's submission hook (native_observer,
// observed_submission) is heard, an executed copy stays pending (never
// offered) until that hook runs after the native call returned
// (held_for_submission): a Present on another thread (a frame-generation
// pacer, a separate submission thread) meanwhile keeps reading the copy
// offered before it. A copy that ran on the presenting queue is then
// offered, ordered by queue order before the Present's reads (its write was
// submitted there first); without the hook heard it is offered at the
// execution and relies on the game submitting and presenting from one
// thread. The presenting queue never waits for a copy on the GPU: on D3D12
// one that ran on another queue is offered by the rule for every copy the
// add-on records into a game's list (native_observer::copy_readable). The
// hook signals that queue's fence after the native call, and the copy is
// offered once the CPU sees the fence reach that value (GetCompletedValue, no
// wait) or the game's own fences order the presenting queue after it; until
// then the copy offered before it stays offered (the layer is at least one
// frame late by design, E2). Stellar Blade's and The Witcher 3's copies
// ran on another queue than the presenting one in their dumps (both load
// Streamline), so refusing such copies would remove their layer protection. A
// GPU wait of the presenting queue for that fence (10-05) froze Stellar Blade
// with frame generation for a second: the game's queue may be paced by, or
// wait for, presenting-queue work queued after such a wait. A copy without
// either proof (its submission unobserved, its fence not created or
// signalled) is not offered to another queue, and one whose list ran again is
// not offered at all (replayed). D3D11 runs every copy on its immediate
// context, the presenting queue, so it never needs a fence.
// Copies are allocated outside the tracker's lock and destroyed outside it
// through a device alive meanwhile (presenting, recording or being
// destroyed); a retired copy of another device is destroyed under it.
namespace sunshine_streamline::depth_capture {
  enum class clear_copy_refusal : std::uint8_t; // streamline_depth_capture.h
}

namespace sunshine_game3d::ui_layer {
  namespace api = reshade::api;
  using clear_copy_refusal = sunshine_streamline::depth_capture::clear_copy_refusal;
  inline constexpr unsigned max_candidates = 3; // game3d_debug::ui_layer_count
  // Every reason a qualifying clear's copy is refused (clear_copy_refusal
  // but none; depth_capture::clear_copy_refusal_count). unproven is a first
  // clear deferred until its recording closes (option 2), counted with them.
  inline constexpr unsigned refusal_reasons = 10;
  inline constexpr std::uint32_t confirm_clears = 3;
  inline constexpr std::uint64_t max_clear_gap_ms = 250;

  // Resource formats that can carry blended UI coverage in alpha: 8 bits or
  // more (the R8G8B8A8, B8G8R8A8, R16G16B16A16 and R32G32B32A32 families).
  bool alpha_format(api::format format);
  // The format a layer copy of a target is stored and read as: the format of
  // the view the game cleared it through (ClearRenderTargetView's RTV or the
  // render-pass entry's), or, for a view without one, the typed resource's
  // own. Only a UNORM, FLOAT or SRGB view of an alpha family is a layer
  // (R8G8B8A8 and B8G8R8A8 UNORM or SRGB, R16G16B16A16 FLOAT or UNORM,
  // R32G32B32A32 FLOAT); an SRGB view stays SRGB, so the copy reads the
  // linear values the game blended, as the premultiplied bound needs. A
  // typeless resource without a view format, an integer or SNORM view, or a
  // view outside the resource's family is not a layer (unknown).
  api::format layer_format(api::format resource, api::format view);
  // Sunshine_UIDetectionFlags of the layer slot for a copy of this format
  // (ui_detection::layer_detection_flags): the premultiplied bound of V1 (no color above twice its alpha: UI blended over
  // transparent black, allowing tints brighter than white) and, for a float
  // view (layer_format: R16G16B16A16 or R32G32B32A32 FLOAT; a UNORM view has
  // none), HDR headroom. A copy with color but no alpha fails that bound
  // nearly everywhere and is V1-invalid for that frame.
  std::uint32_t detection_flags(api::format format);
  // A single-sample 2D color target at the output size cleared whole to
  // exactly (0, 0, 0, 0): without rectangles, or with one that covers the
  // whole target (a partial clear, such as a viewport strip, is not a layer
  // clear). Callers separately exclude swapchain back buffers.
  bool qualifies(const api::resource_desc &desc, const float color[4], std::uint32_t width, std::uint32_t height,
    std::uint32_t rect_count, const api::rect *rects);

  // latest()'s recency gate, on game-clock ticks: the layer is still
  // being cleared (its newest recorded copy is at most max_clear_gap_ms old)
  // and the offered copy belongs to that unbroken run of copies (recorded at
  // most max_clear_gap_ms before the newest). After a gap in clears or in
  // demand the first new copy refreshes the newest tick while it is still
  // held (its submission hook, its fence on another queue), so without the
  // second bound the copy from before the gap, up to the ring's release time
  // old, was offered as this frame's layer.
  constexpr bool recent_copy(std::uint64_t now_ms, std::uint64_t newest_tick, std::uint64_t offered_tick) {
    return now_ms >= newest_tick && now_ms - newest_tick <= max_clear_gap_ms && newest_tick >= offered_tick &&
      newest_tick - offered_tick <= max_clear_gap_ms;
  }

  // Pure selection state of the live tracker; no GPU or runtime calls. It
  // tracks up to tracker_capacity targets. A target takes its own entry, a
  // free one or one not cleared within max_clear_gap_ms. With every entry
  // recent it may replace only an unconfirmed entry cleared earlier in the
  // same frame (the earliest such): the targets cleared last in a frame (UI
  // draws last) keep their entries and a confirmed layer is never displaced.
  // Otherwise the newcomer is dropped and counted (dropped()). Of more
  // targets than entries cleared every frame in one order, the ones cleared
  // first are dropped at their turn while every entry is still recent, so
  // the last tracker_capacity settle instead of evicting one another each
  // frame.
  inline constexpr unsigned tracker_capacity = 32;
  class layer_tracker {
  public:
    // A qualifying clear. True when it is the active layer's first clear since
    // the last Present, which is when its previous-frame content is copied.
    bool clear(std::uint64_t resource, std::uint64_t now_ms);
    // A Present: choose the active layer among confirmed targets.
    void present(std::uint64_t now_ms);
    std::uint64_t active() const { return active_; }
    // The Present count: a copy records frame() when it is recorded.
    std::uint64_t frame() const { return frame_; }
    // Presents observed since a copy recorded when frame() read frame: 1 when
    // the copy was recorded after the previous Present and this Present was
    // observed, so the copy holds the frame that previous Present showed; 2
    // when an interval passed without a newer one offered (an older copy
    // still offered while a newer one is held reads its own count); 0 within
    // the copy's own interval, or for a frame after frame() (before a reset).
    std::uint32_t presents_since(std::uint64_t frame) const {
      return frame <= frame_ && frame_ - frame <= 0xffffffffu ? static_cast<std::uint32_t>(frame_ - frame) : 0u;
    }
    // Qualifying clears of targets that found no entry, since construction
    // or reset.
    std::uint64_t dropped() const { return dropped_; }
    void reset() { *this = {}; }
  private:
    struct entry {
      std::uint64_t resource{}, last_ms{}, order{}, frame{};
      std::uint32_t streak{}; // Frames with a clear, each within max_clear_gap_ms of the last.
    };
    bool confirmed(const entry &value, std::uint64_t now_ms) const {
      return value.resource && value.streak >= confirm_clears && now_ms >= value.last_ms &&
        now_ms - value.last_ms <= max_clear_gap_ms;
    }
    std::array<entry, tracker_capacity> entries_{};
    std::uint64_t order_{}, frame_{}, active_{}, dropped_{};
    bool captured_since_present_{};
  };

  // Queue order puts a live copy before the Present's reads only when the
  // queue that executed it (0: none yet) is the presenting one (0: unknown).
  // A copy recorded on the presenting queue itself (D3D11's immediate
  // context) executed there; one recorded into a game list, on the queue that
  // ran the list.
  constexpr bool presented_in_order(std::uint64_t executed, std::uint64_t presenting) {
    return presenting && executed == presenting;
  }
  static_assert(presented_in_order(5, 5) && !presented_in_order(6, 5) && !presented_in_order(0, 0) &&
    !presented_in_order(5, 0));

  // How the presenting queue's reads of a copy are ordered after it. queue:
  // it ran on the presenting queue. fence_passed: it ran on another queue and
  // the CPU saw that queue's fence reach the value signalled after it.
  // unordered: nothing orders them, and it is not read. ordered: it ran on
  // another queue and may still run, and the game's own fences order
  // everything the presenting queue submits from its offer on after it.
  enum class read_order : std::uint32_t { queue, fence_passed, unordered, ordered };
  const char *name(read_order value);
  // A copy run on another queue owes a fence signal after its submission
  // (pure): on D3D12 only (D3D11's immediate context is the presenting
  // queue).
  constexpr bool owes_signal(bool d3d12, std::uint64_t executed, std::uint64_t presenting) {
    return d3d12 && executed && !presented_in_order(executed, presenting);
  }
  // An executed D3D12 copy is held pending (never offered, never rewritten)
  // until the submission hook runs after its native ExecuteCommandLists
  // returned, since ReShade reports the execution before that call: one on
  // the presenting queue is then offered in queue order, one owing a fence
  // signal (owes_signal) gets it recorded. A reset of its list first releases
  // it (unobserved: only the presenting queue it ran on may read it). A D3D11
  // copy and one no listener can see are not held: the submission hook was
  // not heard within listener_window_ms (the capture owner's observer
  // inactive), so its submission is not observed (pure).
  inline constexpr std::uint64_t listener_window_ms = 1000;
  constexpr bool held_for_submission(bool d3d12, std::uint64_t executed, bool listening) {
    return d3d12 && listening && executed;
  }
  // A copy whose fence signal is recorded stays held (pending, never written
  // again) while the CPU sees its queue's fence below that value (completed:
  // GetCompletedValue, never a wait; a removed device reads UINT64_MAX, which
  // reaches it) (pure).
  constexpr bool fence_pending(std::uint64_t signalled, std::uint64_t completed) {
    return signalled && completed < signalled;
  }
  static_assert(owes_signal(true, 6, 5) && !owes_signal(false, 6, 5) && !owes_signal(true, 5, 5) &&
    !owes_signal(true, 0, 5) && owes_signal(true, 6, 0) && held_for_submission(true, 5, true) &&
    held_for_submission(true, 6, true) && !held_for_submission(true, 5, false) && !held_for_submission(false, 5, true) &&
    !held_for_submission(true, 0, true) && fence_pending(3, 2) &&
    !fence_pending(3, 3) && !fence_pending(3, 4) && !fence_pending(3, UINT64_MAX) && !fence_pending(0, 0));

  // Where one add-on copy is in its queue order (copy_order). The pending
  // phases (recorded, owed, fenced) hold its storage: it is not written
  // again, and only a fenced one may be offered (native_observer::
  // copy_readable). The other phases name what its submission left.
  enum class order_phase : std::uint8_t {
    idle,       // Nothing recorded, or no list wrote it before every carrier was reset.
    recorded,   // Recorded; no carrier executed yet.
    owed,       // Executed; held for the submission hook after the native call (owed: that native list).
    fenced,     // The hook ran and signalled its queue's fence; the CPU has not seen the fence reach it.
    executed,   // No hook ran after the latest execution and none was owed or awaited.
    unobserved, // The owed hook or fence signal never came (its list was reset first, or no listener was heard).
    observed,   // The submission hook ran after the latest execution's native call.
  };
  // The queue order of one add-on copy recorded into a game list: a live ring
  // entry's or a Dump 3D census copy's, both moved by the transitions below
  // (pure). carriers: the game lists carrying the copy (0: none). queue: the
  // queue that executed it last (0 not yet). owed: the native list whose
  // submission hook it is held for (phase owed only). fence,
  // fence_generation: the queue fence's slot and generation, signalled: the
  // value signalled after it (phase fenced, and observed after it). observed()
  // is the proof a D3D12 census copy needs (a live copy never reads it).
  // position: that execution's place in the queue-order model. replayed: a
  // D3D12 list wrote it a second time, perhaps under a Present's read: it is
  // never read any more, and its storage stays held as after one execution.
  struct copy_order {
    std::array<std::uint64_t, 2> carriers{};
    std::uint64_t queue{}, owed{};
    int fence = -1;
    std::uint64_t fence_generation{}, signalled{};
    sunshine_streamline::native_observer::position position{};
    bool replayed{};
    order_phase phase = order_phase::idle;
    constexpr bool carries(std::uint64_t list) const { return list && (carriers[0] == list || carriers[1] == list); }
    constexpr bool carried() const { return carriers[0] || carriers[1]; }
    constexpr bool pending() const {
      return phase == order_phase::recorded || phase == order_phase::owed || phase == order_phase::fenced;
    }
    // Held for its fence (fenced).
    constexpr bool awaiting() const { return phase == order_phase::fenced; }
    // One execution wrote it, and its submission is not still under way.
    constexpr bool written() const { return queue && !owed && !replayed; }
    // The submission hook ran after the latest execution's native call.
    constexpr bool observed() const { return phase == order_phase::fenced || phase == order_phase::observed; }
    constexpr bool unobserved() const { return phase == order_phase::unobserved; }
  };
  // Recorded into a list (list: ReShade's command list; native: its native
  // handle). One recorded on the presenting queue itself (D3D11's immediate
  // context) executed there at once: true, readable now. Otherwise it is
  // pending until a list carrying it executes, on the queue that runs it.
  constexpr bool order_recorded(copy_order &c, std::uint64_t list, std::uint64_t native, std::uint64_t presenting) {
    c = {};
    if (native && native == presenting) {
      c.queue = native;
      c.phase = order_phase::executed;
      return true;
    }
    c.carriers[0] = list;
    c.phase = order_phase::recorded;
    return false;
  }
  // A carrying list executed on queue (native_list: its native handle; 0 for
  // D3D11's ExecuteCommandList on the immediate context). This execution
  // writes the copy again, so a fence value signalled after an earlier one,
  // and the hook's proof of it, no longer cover it; on D3D12, where another
  // queue may be reading it, it is replayed. ReShade reports a D3D12
  // execution before the native call, so while the submission hook is heard
  // (listening) the copy is held for that hook (held_for_submission); one
  // owing a fence signal without a listener is unobserved. True when it is
  // not held.
  constexpr bool order_executed(copy_order &c, std::uint64_t native_list, std::uint64_t queue, bool d3d12,
      bool listening, std::uint64_t presenting) {
    c.replayed = d3d12 && c.queue;
    c.queue = queue;
    c.fence = -1;
    c.fence_generation = c.signalled = 0;
    c.position = {};
    const bool owes = native_list && owes_signal(d3d12, c.queue, presenting);
    c.owed = native_list && held_for_submission(d3d12, c.queue, listening) ? native_list : 0;
    c.phase = c.owed ? order_phase::owed : owes && !listening ? order_phase::unobserved : order_phase::executed;
    return !c.pending();
  }
  // The submission hook ran after the owed native call returned, for a copy
  // held for it (owed) run on the presenting queue: true when it is readable
  // now (queue order).
  constexpr bool order_submitted(copy_order &c) {
    if (c.phase != order_phase::owed) return false;
    c.owed = 0;
    c.phase = order_phase::observed;
    return true;
  }
  // The submission hook ran after the owed native call returned, for a copy
  // held for it (owed) run on another queue, and signalled that queue's fence
  // (slot, generation) with value after it (0: none could be signalled);
  // position: that submission's place in the queue-order model. The copy stays
  // held until the CPU sees the fence reach value; true when it is not held,
  // without one (no other queue may read it).
  constexpr bool order_signalled(copy_order &c, int slot, std::uint64_t generation, std::uint64_t value,
      const sunshine_streamline::native_observer::position &position = {}) {
    if (c.phase != order_phase::owed) return false;
    c.owed = 0;
    c.fence = slot;
    c.fence_generation = generation;
    c.signalled = value;
    c.position = position;
    c.phase = value ? order_phase::fenced : order_phase::observed;
    return !value;
  }
  // A carrying list was reset (native_list: its native handle): it carries the
  // copy no more. A copy no executed list wrote drops back (pending no more,
  // never readable). The hook the list's execution owed can no longer come (it
  // is matched within that submission): a copy held for it executed without it
  // and is released, unobserved (true). One whose fence signal is recorded
  // stays held for its fence (a list may be reset as soon as it was submitted,
  // while its work still runs).
  constexpr bool order_reset(copy_order &c, std::uint64_t list, std::uint64_t native_list) {
    bool unsigned_execution = native_list && c.owed == native_list;
    if (c.carries(list)) {
      for (auto &k : c.carriers) if (k == list) k = 0;
      if (!c.carried() && c.phase == order_phase::recorded) c.phase = order_phase::idle;
      else if (!c.carried() && c.phase == order_phase::owed) unsigned_execution = true;
    }
    if (!unsigned_execution) return false;
    c.owed = 0;
    c.phase = order_phase::unobserved;
    return true;
  }
  // The CPU read the fence of a copy held for it (fence_alive: its record
  // still holds the fence it was signalled on; completed: GetCompletedValue,
  // never a wait). True when the fence reached its value. One whose record is
  // gone can never be seen complete: it is released, never readable through
  // that fence.
  constexpr bool order_settled(copy_order &c, bool fence_alive, std::uint64_t completed) {
    if (!c.awaiting() || (fence_alive && fence_pending(c.signalled, completed))) return false;
    c.phase = order_phase::observed;
    if (fence_alive) return true;
    c.fence = -1;
    c.fence_generation = c.signalled = 0;
    return false;
  }
  // A held live copy no carrying list executed or reset for too long, or
  // whose submission hook never came, is abandoned: it holds nothing any
  // more and is never offered. One whose fence signal is recorded is not
  // abandoned (its queue may still write it). True when it was abandoned.
  constexpr bool order_abandoned(copy_order &c) {
    if (c.phase != order_phase::recorded && c.phase != order_phase::owed) return false;
    c = {};
    return true;
  }
  static_assert([] {
    constexpr std::uint64_t list = 0x100, native = 0x200, presenting = 0x10, other = 0x20;
    // The presenting queue's own copy (D3D11 immediate) is readable at once.
    copy_order a;
    const bool immediate = order_recorded(a, list, presenting, presenting) && a.queue == presenting && !a.carried();
    // A cross-queue D3D12 copy: held for the hook, then for its fence, then
    // readable; a reset after its submission keeps it held.
    copy_order b;
    const bool cross = !order_recorded(b, list, native, presenting) && b.pending() && b.carries(list) &&
      !order_executed(b, native, other, true, true, presenting) && b.owed == native &&
      !order_signalled(b, 2, 7, 3, {1, 5, true}) && b.awaiting() && b.observed() && !order_reset(b, list, native) &&
      b.awaiting() && !order_settled(b, true, 2) && b.pending() && order_settled(b, true, 3) && !b.pending() &&
      b.signalled == 3 && b.written();
    // Executed again: the earlier proof and fence value no longer cover it,
    // and it is never read any more, on D3D12; D3D11 runs both in order.
    copy_order i;
    order_recorded(i, list, native, presenting);
    order_executed(i, 0, presenting, false, false, presenting);
    order_executed(i, 0, presenting, false, false, presenting);
    const bool again = !order_executed(b, native, other, true, true, presenting) && !b.observed() && !b.signalled &&
      b.replayed && !order_signalled(b, 2, 7, 4) && order_settled(b, true, 4) && !b.written() && i.written();
    // A reset before the hook: readable, unobserved.
    copy_order c;
    order_recorded(c, list, native, presenting);
    order_executed(c, native, other, true, true, presenting);
    const bool unsigned_reset = order_reset(c, list, native) && c.unobserved() && !c.pending() && !c.observed();
    // Reset unexecuted: drops back, never readable.
    copy_order d;
    order_recorded(d, list, native, presenting);
    const bool dropped = !order_reset(d, list, native) && !d.pending() && !d.queue;
    // A record gone: released without being readable.
    copy_order e;
    order_recorded(e, list, native, presenting);
    order_executed(e, native, other, true, true, presenting);
    order_signalled(e, 1, 4, 9);
    const bool lost = !order_settled(e, false, 0) && !e.pending() && !e.signalled && e.fence < 0;
    // Abandoned while recorded or owed, never once fenced.
    copy_order f, g, h;
    order_recorded(f, list, native, presenting);
    order_recorded(g, list, native, presenting);
    order_executed(g, native, other, true, true, presenting);
    order_recorded(h, list, native, presenting);
    order_executed(h, native, other, true, true, presenting);
    order_signalled(h, 1, 4, 9);
    const bool abandoned = order_abandoned(f) && f.phase == order_phase::idle && !f.carried() && order_abandoned(g) &&
      !g.pending() && !g.owed && !g.carried() && !g.written() && !order_abandoned(h) && h.awaiting();
    return immediate && cross && again && unsigned_reset && dropped && lost && abandoned;
  }());

  // A Dump 3D census copy is read only with CPU proof that its write completed
  // before the dump's reads on reading_queue, never with a GPU wait
  // (census_verdict): on D3D11 it executed on the reading queue; on D3D12 the
  // submission hook ran after its one execution (observed), and it ran on the
  // reading queue or its queue's fence reached the value signalled after it.
  // The dump defers while a copy is undecided (census_waiting), for at most
  // census_wait_ms after it was armed, and then omits each copy without that
  // proof, naming its status.
  inline constexpr std::uint64_t census_wait_ms = 1000;
  enum class census_status : std::uint32_t {
    captured,            // Proven: read in queue or fence order.
    not_executed,        // No list carrying it executed yet.
    reset_unexecuted,    // Every list carrying it was reset before executing.
    awaiting_submission, // Executed; the submission hook has not run after the native call.
    awaiting_fence,      // Its queue's fence has not reached the value signalled after it.
    unordered,           // Nothing can prove it: run twice, submission not observed, or no fence value.
  };
  // The row status of a census copy: captured is captured_before_clear.
  const char *name(census_status value);
  // An undecided copy, which the dump waits for (census_pending).
  constexpr bool census_waiting(census_status value) {
    return value == census_status::not_executed || value == census_status::awaiting_submission ||
      value == census_status::awaiting_fence;
  }
  struct census_result {
    census_status status{};
    read_order order{read_order::unordered}; // captured: queue or fence_passed.
    const char *reason{};                    // unordered: replayed, submission_not_observed or no_fence.
  };
  constexpr census_result census_verdict(const copy_order &c, bool d3d12, std::uint64_t reading_queue) {
    using status = census_status;
    if (!c.queue) return {c.pending() ? status::not_executed : status::reset_unexecuted};
    if (c.replayed) return {status::unordered, read_order::unordered, "replayed"};
    if (c.pending()) return {c.awaiting() ? status::awaiting_fence : status::awaiting_submission};
    if (c.unobserved() || (d3d12 && !c.observed()))
      return {status::unordered, read_order::unordered, "submission_not_observed"};
    const bool same = presented_in_order(c.queue, reading_queue);
    if (!same && !c.signalled) return {status::unordered, read_order::unordered, "no_fence"};
    return {status::captured, same ? read_order::queue : read_order::fence_passed};
  }
  static_assert([] {
    constexpr std::uint64_t list = 0x100, native = 0x200, reading = 0x10, other = 0x20;
    const auto is = [](const copy_order &c, bool d3d12, std::uint64_t queue, census_status status) {
      return census_verdict(c, d3d12, queue).status == status;
    };
    // D3D11 immediate: captured in queue order at once.
    copy_order a;
    order_recorded(a, list, reading, reading);
    const bool immediate = is(a, false, reading, census_status::captured) &&
      census_verdict(a, false, reading).order == read_order::queue;
    // D3D12 on the reading queue: held for the hook, whether or not its list
    // is reset.
    copy_order b;
    order_recorded(b, list, native, reading);
    const bool recorded = is(b, true, reading, census_status::not_executed);
    order_executed(b, native, reading, true, true, reading);
    const bool owed = is(b, true, reading, census_status::awaiting_submission);
    order_submitted(b);
    const bool carried = is(b, true, reading, census_status::captured);
    order_reset(b, list, native);
    const bool same = is(b, true, reading, census_status::captured) &&
      census_verdict(b, true, reading).order == read_order::queue;
    // ... but read on another queue nothing orders it.
    const bool elsewhere = is(b, true, other, census_status::unordered);
    return immediate && recorded && owed && carried && same && elsewhere;
  }());

  // Live copies: a ring of add-on owned copies (ring_capacity at most). A
  // before-clear copy goes to an entry other than the newest one a Present
  // may read without a hold and the one latest() last offered (its reader is
  // registered only by bound()) whose last reader, a renderer submission
  // (bound()), completed and whose own copy is not pending; with every entry
  // busy the ring grows, and once full that copy is skipped (counted,
  // take_stats, and logged once: saturated). A recorded copy is pending until
  // a list carrying it executes (on D3D12, until the submission hook ran
  // after the native call, and when it owes a fence signal until the CPU saw
  // the fence reach it: held_for_submission, fence_pending). A clear
  // therefore needs the newest readable entry, one entry per copy held for
  // its fence (one per frame the copy's queue runs behind), one per earlier
  // offered copy still read by an unfinished Present (one per frame the
  // presenting queue runs behind) and the target: 2L + 2 with both queues L
  // frames behind, 6 at L = 2. The ring only grows when every entry is busy,
  // so a game that needs three entries allocates three. Pure: no GPU or
  // runtime calls.
  inline constexpr unsigned ring_capacity = 6;
  struct ring_choice {
    int index = -1;        // The entry to write; -1 when saturated.
    bool allocate = false; // index is a new entry.
  };
  // allocated: entries [0, count) exist; free[i]: entry i's readers
  // completed and its copy neither pending nor being allocated; age[i]: its
  // capture id (smaller is older; UINT64_MAX for an entry whose allocation
  // failed, the least preferred: allocated again only when no entry with a
  // copy is free); newest: the newest entry a Present may read that nothing
  // holds (-1: none); reading: the entry latest() last offered (-1: none).
  // The oldest free entry other than those two wins.
  inline ring_choice choose_ring_entry(unsigned count, const std::array<bool, ring_capacity> &free,
      const std::array<std::uint64_t, ring_capacity> &age, int newest, int reading = -1) {
    ring_choice choice;
    for (unsigned i = 0; i != count && i != ring_capacity; ++i)
      if (int(i) != newest && int(i) != reading && free[i] && (choice.index < 0 || age[i] < age[unsigned(choice.index)]))
        choice.index = int(i);
    if (choice.index < 0 && count < ring_capacity) choice = {int(count), true};
    return choice;
  }

  // What skipped copies cost (take_stats, skip_gap_max_us): how long the
  // layer went without a recorded copy while copies were skipped. A skip
  // measures the time since the newest recorded copy, and the first copy
  // recorded after skips the whole gap. Streamed frames in that gap read a
  // layer up to that much older than one refreshed at every clear, however
  // fast the game presents; a ring that stays full keeps the gap growing.
  // Only time while the layer keeps being cleared counts: an interval
  // between clears longer than max_clear_gap_ms (no demand, a stall) is
  // left out. Pure; the caller keeps the maximum and resets it with the
  // ring.
  struct skip_gap {
    std::uint64_t last_us{}; // The last clear, recorded or skipped (0: none).
    std::uint64_t gap_us{};  // Time since the newest recorded copy.
    bool skipped{};          // A copy was skipped since it.
    constexpr void advance(std::uint64_t now_us) {
      if (last_us && now_us > last_us && now_us - last_us <= max_clear_gap_ms * 1000) gap_us += now_us - last_us;
      last_us = now_us;
    }
    // A skipped copy: the gap so far.
    constexpr std::uint64_t skip(std::uint64_t now_us) {
      advance(now_us);
      skipped = true;
      return gap_us;
    }
    // A recorded copy: the whole gap when copies were skipped since the
    // last one, else 0.
    constexpr std::uint64_t record(std::uint64_t now_us) {
      advance(now_us);
      const auto gap = skipped ? gap_us : 0;
      gap_us = 0;
      skipped = false;
      return gap;
    }
  };
  static_assert([] {
    skip_gap g;
    const bool plain = g.record(10) == 0 && g.record(20) == 0; // No skip: no gap.
    const bool skipped = g.skip(30) == 10 && g.skip(40) == 20 && g.record(50) == 30 && g.record(60) == 0;
    // A lapse in clears (no demand) is no part of a gap, before or after a skip.
    const auto lapse = max_clear_gap_ms * 1000 + 1;
    const bool lapsed = g.skip(60 + lapse) == 0 && g.skip(70 + lapse) == 10 &&
      g.record(80 + 2 * lapse) == 10 && g.record(90 + 2 * lapse) == 0;
    return plain && skipped && lapsed;
  }());

  struct live_capture {
    api::resource copy{};       // Add-on owned, shader_resource state between uses.
    api::resource_view view{};  // The copy's shader view, for direct binding.
    // What puts the copy before the reads this Present submits on its queue
    // (never unordered when offered).
    read_order order{read_order::unordered};
    // The fence value signalled after the copy on another queue (0: none).
    std::uint64_t fence_value{};
    std::uint64_t capture_id{}; // The offered entry's copy id; never zero when valid.
    std::uint64_t tick{};       // Game clock when the offered copy was recorded.
    std::uint32_t format{};     // Typed format of the copy.
    // Presents observed since the offered copy (layer_tracker::
    // presents_since): the copy holds the frame of the Present that many back.
    std::uint32_t presents_since_copy{};
    std::uint64_t executed_queue{}; // The native queue that executed the copy.
  };
  // The active layer's offered copy for reads the Present on queue submits
  // there, on its immediate list (the newest one that ran on queue or that
  // native_observer::copy_readable lets it read; it never waits), while its
  // newest recorded copy was recorded less than max_clear_gap_ms ago and the
  // offered one at most that long before it (recent_copy). capture_id, tick
  // and presents_since_copy all describe the offered copy. The first copy of
  // each order offered from another queue than the presenting one is logged. Each
  // call also asks for the next copies: the layer is tracked and copied only
  // while UI detection keeps asking.
  bool latest(api::command_queue *queue, std::uint64_t now_ms, live_capture &out);
  // The live copies since the last call, for the periodic timing line:
  // recorded copies, copies skipped by a saturated ring, and Presents
  // latest() offered a copy to with that copy's presents_since_copy (sum
  // and maximum), the longest skip gap (skip_gap, microseconds) and the
  // qualifying clears the tracker dropped with every entry taken
  // (targets_dropped); the qualifying D3D12 clears whose copy the capture
  // owner refused, by reason (refused_by, indexed by clear_copy_refusal - 1:
  // a refused target is never tracked, so it can never be the layer), and
  // the recorded copies that left and restored an enhanced layout
  // (copies_enhanced, of copies) and those of a simultaneous-access target
  // its clearing list named no state for, from its implicit promotion
  // (copies_promoted, of copies: option 2, clear_copy_basis::promoted). The
  // counters restart with each call.
  struct stats {
    std::uint64_t copies{}, skipped{}, offers{}, presents_since_sum{}, skip_gap_max_us{}, targets_dropped{};
    std::uint32_t presents_since_max{};
    std::array<std::uint64_t, refusal_reasons> refused_by{};
    std::uint64_t copies_enhanced{}, copies_promoted{};
    std::uint64_t refused() const {
      std::uint64_t total{};
      for (const auto value : refused_by) total += value;
      return total;
    }
  };
  stats take_stats();
  // The reason of the newest qualifying clear whose copy the capture owner
  // refused, while that clear was at most a second (the layer's demand
  // window) before now_ms; none otherwise. Where no UI mask decides and no
  // layer is offered, the panel names it as the cause.
  clear_copy_refusal refused_at_clear(std::uint64_t now_ms);
  // The native observer's submission listener (native_observer::
  // set_submission_listener): after a native submission that ran a list
  // carrying a held live copy, releases a copy run on the presenting queue
  // (queue order), and for one run on another queue signals that queue's
  // fence (created on first use, one per device and queue) and records the
  // value with the copy. Submissions of lists carrying no held copy return
  // before any lock; each call only stamps that the listener is heard.
  void observed_submission(std::uint64_t queue, unsigned count,
    const sunshine_streamline::native_observer::command_identity *commands) noexcept;

  struct candidate {
    // Add-on owned, shader_resource state; empty unless its write is proven
    // complete before the reading queue's reads (census_status::captured).
    api::resource copy{};
    std::uint64_t source{};  // Game resource handle, identity only.
    std::uint32_t width{}, height{}, format{}; // DXGI format of the copy.
    std::uint32_t clears{};  // Qualifying clears seen while armed.
    bool active{};           // The live tracker's layer when the census was taken.
    // Still undecided when taken: being allocated, or census_waiting.
    bool waiting{};
    // How the reading queue's reads are ordered after a captured copy.
    read_order order{read_order::unordered};
    // The queue that executed the copy last (0: none) and the fence value
    // signalled after it on another queue (0: none).
    std::uint64_t executed_queue{}, fence_value{};
    // Presents observed since the copy was recorded (layer_tracker::presents_since).
    std::uint32_t presents_since_copy{};
    const char *unordered_reason{}; // census_result::reason of an unordered copy.
    const char *status = "observed";
  };

  // Test add-on only (SunshineUILayerTestLive): the live copy's queue facts,
  // as the last latest() or layer clear left them (the query itself never
  // settles or offers a copy). capture_id is the newest recorded copy's
  // and offered_id that of the copy latest() last offered; executed_queue the
  // queue that ran the offered copy; in_order whether queue or fence
  // order puts that copy before the Present's reads, order how (read_order)
  // and fence_value the value signalled after it (0: none);
  // presents_since_copy the offered copy's count, as latest() reports it;
  // owing the copies held for the submission hook, and awaiting those whose
  // fence signal is recorded but whose fence the CPU has not seen reach it.
  // census_copies counts an armed census's recorded copies, census_pending
  // those still undecided read on the presenting queue (census_waiting), and
  // census_awaiting those held for their fence.
  struct test_live_state {
    std::uint64_t capture_id{}, executed_queue{}, presenting_queue{};
    std::uint32_t presents_since_copy{}, in_order{};
    std::uint64_t fence_value{}, offered_id{};
    std::uint32_t order{}, owing{}, awaiting{};
    std::uint32_t census_copies{}, census_pending{}, census_awaiting{};
    // The offered copy (api::resource handle) and the live copies' format.
    std::uint64_t offered_copy{};
    std::uint32_t format{};
    // Since the add-on loaded (take_stats does not restart them): the
    // qualifying clears refused by reason (stats::refused_by), the recorded
    // live copies, those recorded with enhanced barriers and those from an
    // implicit promotion (stats::copies_promoted).
    std::array<std::uint64_t, refusal_reasons> refused_by{};
    std::uint64_t copies{}, copies_enhanced{}, copies_promoted{};
  };

  // A renderer submission read the live copy capture_id (a direct binding or
  // the copy into the renderer's slot): that ring entry is not rewritten
  // until fence reaches value (renderer::completion_fence and
  // claim_completion_value, signalled at that Present's finish_present).
  void bound(api::device *device, std::uint64_t capture_id, api::fence fence, std::uint64_t value);

  void register_events();
  void unregister_events();
  // Every Present of the foreground swapchain only: output size, back buffers
  // (cached until the swapchain, its size or buffer count, or its first
  // buffer changes, or ReShade reports it created or resized), the presenting
  // queue and the live tracker's frame boundary, all only while the layer is
  // wanted. Otherwise it only retires the live copies once the layer was not
  // asked for in 10 s (a shorter lapse reuses them) and destroys retired
  // copies once due.
  void observe_output(api::swapchain *swapchain, api::command_queue *queue);
  void arm();
  // An armed census has an undecided copy (census_waiting on the presenting
  // queue, or one still being allocated): the dump waits for its proof, at
  // most census_wait_ms after it was armed. Settles copies held for their
  // fence first (GetCompletedValue, never a wait).
  bool census_pending();
  // Stops the census and hands over its candidates, judged for reads on
  // reading_queue (census_verdict). Only a captured copy keeps its handle; the
  // others are retired (once no list can still write them) and name their
  // status. A kept copy stays valid while its device lives; the caller either
  // keeps a reference and destroys its handle, or passes it to retire().
  std::vector<candidate> take(api::device *&device, std::uint64_t reading_queue);
  // Destroys a copy once no game command list can still write it (after
  // live_release_ms: a list still carrying it may run again).
  void retire(api::device *device, api::resource copy);
  // Drops an armed census whose dump was withdrawn.
  void cancel();
}
