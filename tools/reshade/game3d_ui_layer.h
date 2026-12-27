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
// carrying it. On D3D12 the add-on's submission hook (native_observer,
// observed_submission) tells it once the native ExecuteCommandLists returned,
// and until then the copy stays pending (never offered): a Present on another
// thread (a frame-generation pacer, a separate submission thread) meanwhile
// keeps reading the copy offered before it. A copy that ran on the presenting
// queue is then offered, ordered by queue order before the Present's reads
// (its write was submitted there first).
// The presenting queue never waits for a copy on the GPU: on D3D12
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
// either proof is not offered to another queue, and one whose list ran again is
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
  // held (its submission, its fence on another queue), so without the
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
  // A copy whose fence signal is recorded stays held (pending, never written
  // again) while the CPU sees its queue's fence below that value (completed:
  // GetCompletedValue, never a wait; a removed device reads UINT64_MAX, which
  // reaches it) (pure).
  constexpr bool fence_pending(std::uint64_t signalled, std::uint64_t completed) {
    return signalled && completed < signalled;
  }
  static_assert(fence_pending(3, 2) && !fence_pending(3, 3) && !fence_pending(3, 4) && !fence_pending(3, UINT64_MAX) &&
    !fence_pending(0, 0));

  // Where one add-on copy is in its queue order (copy_order). The pending
  // phases (recorded, fenced) hold its storage: it is not written again, and
  // only a fenced one may be offered (native_observer::copy_readable).
  enum class order_phase : std::uint8_t {
    idle,     // Nothing recorded, or every carrier was reset before a submission of one returned.
    recorded, // Recorded; no submission of a carrier returned since.
    fenced,   // Ran on another queue, whose fence the CPU has not seen reach the value signalled after it.
    settled,  // Ran, and nothing holds it.
  };
  // The queue order of one add-on copy recorded into a game list: a live ring
  // entry's or a Dump 3D census copy's, both moved by the transitions below
  // (pure). carriers: the native lists carrying the copy (0: none). queue: the
  // queue that executed it last (0 not yet). fence, fence_generation: the
  // queue fence's slot and generation, signalled: the value signalled after
  // it (0: none). position: that execution's place in the queue-order model.
  // replayed: a D3D12 list wrote it a second time, perhaps under a Present's
  // read: it is never read any more, and its storage stays held as after one
  // execution.
  struct copy_order {
    std::array<std::uint64_t, 2> carriers{};
    std::uint64_t queue{};
    int fence = -1;
    std::uint64_t fence_generation{}, signalled{};
    sunshine_streamline::native_observer::position position{};
    bool replayed{};
    order_phase phase = order_phase::idle;
    constexpr bool carries(std::uint64_t list) const { return list && (carriers[0] == list || carriers[1] == list); }
    constexpr bool carried() const { return carriers[0] || carriers[1]; }
    constexpr bool pending() const { return phase == order_phase::recorded || phase == order_phase::fenced; }
    // Held for its fence (fenced).
    constexpr bool awaiting() const { return phase == order_phase::fenced; }
    // One execution wrote it.
    constexpr bool written() const { return queue && !replayed; }
  };
  // Recorded into list (its native handle). One recorded on the presenting
  // queue itself (D3D11's immediate context) executed there at once and is
  // readable now. Otherwise it is pending until the submission of a list
  // carrying it returned.
  constexpr void order_recorded(copy_order &c, std::uint64_t list, std::uint64_t presenting) {
    c = {};
    if (list && list == presenting) {
      c.queue = list;
      c.phase = order_phase::settled;
      return;
    }
    c.carriers[0] = list;
    c.phase = order_phase::recorded;
  }
  // Before the native call that submits a D3D12 list carrying the copy: one
  // that a submission wrote already is written again, perhaps while another
  // queue reads it. It is replayed, and held as after its first submission.
  // True for its first replay.
  constexpr bool order_submitting(copy_order &c) {
    if (!c.queue) return false;
    const bool first = !c.replayed;
    c.replayed = true;
    c.phase = order_phase::recorded;
    return first;
  }
  // A list carrying the copy ran on queue: on D3D12 its submission returned,
  // at position in the queue-order model; on D3D11 the immediate context ran
  // it. Away from the presenting queue, value was signalled after it on that
  // queue's fence (slot, generation), and it stays held until the CPU sees
  // the fence reach it (0: none could be, and nothing holds it).
  constexpr void order_executed(copy_order &c, std::uint64_t queue, int slot = -1, std::uint64_t generation = 0,
      std::uint64_t value = 0, const sunshine_streamline::native_observer::position &position = {}) {
    c.queue = queue;
    c.fence = slot;
    c.fence_generation = generation;
    c.signalled = value;
    c.position = position;
    c.phase = value ? order_phase::fenced : order_phase::settled;
  }
  // A carrying list was reset: it carries the copy no more. A copy no
  // submission wrote drops back (pending no more, never readable). One held
  // for its fence stays held (a list may be reset as soon as it was
  // submitted, while its work still runs).
  constexpr void order_reset(copy_order &c, std::uint64_t list) {
    if (!c.carries(list)) return;
    for (auto &k : c.carriers) if (k == list) k = 0;
    if (!c.carried() && c.phase == order_phase::recorded) c.phase = order_phase::idle;
  }
  // The CPU read the fence of a copy held for it (fence_alive: its record
  // still holds the fence it was signalled on; completed: GetCompletedValue,
  // never a wait). True when the fence reached its value. One whose record is
  // gone can never be seen complete: it is released, never readable through
  // that fence.
  constexpr bool order_settled(copy_order &c, bool fence_alive, std::uint64_t completed) {
    if (!c.awaiting() || (fence_alive && fence_pending(c.signalled, completed))) return false;
    c.phase = order_phase::settled;
    if (fence_alive) return true;
    c.fence = -1;
    c.fence_generation = c.signalled = 0;
    return false;
  }
  // A held live copy whose carrying list was neither submitted nor reset for
  // too long is abandoned: it holds nothing any more and is never offered. One
  // whose fence signal is recorded is not abandoned (its queue may still write
  // it). True when it was abandoned.
  constexpr bool order_abandoned(copy_order &c) {
    if (c.phase != order_phase::recorded) return false;
    c = {};
    return true;
  }

  // A Dump 3D census copy is read only with CPU proof that its write completed
  // before the dump's reads on reading_queue, never with a GPU wait
  // (census_verdict): it ran once, on the reading queue or on one whose fence
  // reached the value signalled after it.
  // The dump defers while a copy is undecided (census_waiting), for at most
  // census_wait_ms after it was armed, and then omits each copy without that
  // proof, naming its status.
  inline constexpr std::uint64_t census_wait_ms = 1000;
  enum class census_status : std::uint32_t {
    captured,         // Proven: read in queue or fence order.
    not_executed,     // No submission of a list carrying it returned yet.
    reset_unexecuted, // Every list carrying it was reset before executing.
    awaiting_fence,   // Its queue's fence has not reached the value signalled after it.
    unordered,        // Nothing can prove it: run twice, or no fence value.
  };
  // The row status of a census copy: captured is captured_before_clear.
  const char *name(census_status value);
  // An undecided copy, which the dump waits for (census_pending).
  constexpr bool census_waiting(census_status value) {
    return value == census_status::not_executed || value == census_status::awaiting_fence;
  }
  struct census_result {
    census_status status{};
    read_order order{read_order::unordered}; // captured: queue or fence_passed.
    const char *reason{};                    // unordered: replayed or no_fence.
  };
  constexpr census_result census_verdict(const copy_order &c, std::uint64_t reading_queue) {
    using status = census_status;
    if (!c.queue) return {c.pending() ? status::not_executed : status::reset_unexecuted};
    if (c.replayed) return {status::unordered, read_order::unordered, "replayed"};
    if (presented_in_order(c.queue, reading_queue)) return {status::captured, read_order::queue};
    if (c.awaiting()) return {status::awaiting_fence};
    if (!c.signalled) return {status::unordered, read_order::unordered, "no_fence"};
    return {status::captured, read_order::fence_passed};
  }

  // Live copies: a ring of add-on owned copies (ring_capacity at most). A
  // before-clear copy goes to an entry other than the newest one in queue
  // order or complete and the one latest() last offered (its reader is
  // registered only by bound()) whose last reader, a renderer submission
  // (bound()), completed and whose own copy is not pending; with every entry
  // busy the ring grows, and once full that copy is skipped (counted,
  // take_stats, and logged once: saturated). A recorded copy is pending until
  // the submission of a list carrying it returned, and one run on another
  // queue until the CPU saw its fence reach the value signalled after it
  // (fence_pending). A clear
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
  // copy is free); newest: the newest entry in queue order or complete (-1:
  // none); reading: the entry latest() last offered (-1: none).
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
  // set_submission_listener). Before a native submission (queue 0) of a list
  // that carries a layer copy it withdraws one that list wrote already. After
  // it, it releases a copy run on the presenting queue (queue order), and for
  // one run on another queue signals that queue's fence (created on first
  // use, one per device and queue) and records the value with the copy.
  // Submissions of other lists return before any lock.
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
  // awaiting the copies whose fence signal is recorded but whose fence the
  // CPU has not seen reach it.
  // census_copies counts an armed census's recorded copies, census_pending
  // those still undecided read on the presenting queue (census_waiting), and
  // census_awaiting those held for their fence.
  struct test_live_state {
    std::uint64_t capture_id{}, executed_queue{}, presenting_queue{};
    std::uint32_t presents_since_copy{}, in_order{};
    std::uint64_t fence_value{}, offered_id{};
    std::uint32_t order{}, awaiting{};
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
