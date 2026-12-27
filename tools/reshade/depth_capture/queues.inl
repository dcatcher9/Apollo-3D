// SPDX-License-Identifier: GPL-3.0-only
// The capture owner's queues, a part of streamline_depth_capture.cpp
// (included at its end, in the same translation unit): queue places (lookup,
// registration, reclaiming an idle place, COMPUTE producers), producer and
// consumer submissions and their fences, whether another queue may read a
// copy (readable_elsewhere, the reader queue), the submission hooks, retired
// queues, and each queue's newest game execution. Every global these
// functions use stays in the shell in its original order; the shell's part
// declarations name the ones shell code calls.
namespace sunshine_streamline::depth_capture {
  SUNSHINE_CAPTURE_INTERNAL {
    queue_state *known_queue(std::uint64_t native) {
      for (auto &value : capture_queues.queues) if (value && reinterpret_cast<std::uint64_t>(value->queue.p) == native) {
        value->last_use = ++capture_queues.place_clock;
        return value.get();
      }
      return nullptr;
    }
    // The caller owns mutex. Keep the one lookup and unlock/observe/relock order.
    void ensure_queue(std::unique_lock<capture_mutex> &lock, std::uint64_t native) {
      if (!known_queue(native)) {
        lock.unlock();
        observe_queue(native);
        lock.lock();
      }
    }
    queue_state *queue(std::uint64_t native) {
      if (auto *value = known_queue(native)) return value;
      // A COM wrapper and its native queue share private data, just like the
      // command-recording cookie. Never substitute device identity for a queue.
      com_ptr<ID3D12CommandQueue> object;
      std::uint64_t cookie{}; UINT size = sizeof(cookie);
      if (!query_native(native, IID_ID3D12CommandQueue, object) ||
          FAILED(object->GetPrivateData(queue_guid, &size, &cookie)) || size != sizeof(cookie) || !cookie) return nullptr;
      for (auto &value : capture_queues.queues) if (value && value->cookie == cookie) {
        value->last_use = ++capture_queues.place_clock;
        return value.get();
      }
      return nullptr;
    }
    void producer_submitted(slot &value, std::uint64_t native, std::uint64_t fence, bool signaled) {
      if (value.producer_submitted && value.queue != native) {
        invalidate(value, capture_failure::producer_queue_changed);
        value.retirement_unknown = true;
        return; // Never relabel the original producer's fence as another queue.
      }
      value.retirement_unknown |= !signaled;
      // Submitted on the presenting queue (the reader, whose acquisition is
      // the newest: the queue that reads depth now): the Present that shows
      // this copy is decided by this submission's place in that queue's
      // order, not by when the CPU
      // recorded it. A game that records frame N+1 (its evaluation) before
      // its submission thread presents frame N stamped N+1's copy with
      // Present N's ordinal, so its own Present after a hitch never counted
      // it as current (the 10-27 review's P2). The call stamp stays for a
      // copy whose submission on the presenting queue was not seen
      // (presented_by). Until 11-01 any queue that ever acquired depth
      // counted (its diagnostic chosen flag, which stays set), so after FG
      // moved Present to DLSS-G's queue a render queue that presented with FG
      // off earlier stamped its later copies with their submission's Present
      // instead of their call's: frame_presenting gives such a stamp no
      // generated window, so after a freeze of the source age the frame's
      // generated Presents were mono, only where FG had been off earlier in
      // the session (PD9).
      // It is also the newest FG frame's anchor when the copy is that
      // frame's (anchor_frame_generation): its real Present comes after.
      if (!value.producer_submitted && !value.submitted_present)
        if (const auto *presenting = known_queue(native); presenting && reader && presenting->cookie == reader) {
          value.submitted_present = present_ordinal();
          anchor_frame_generation(value.present, value.submitted_present);
        }
      value.producer_submitted = true;
      value.queue = native;
      value.producer_fence = signaled ? fence : 0;
      if (!signaled) invalidate(value, capture_failure::producer_signal_failed);
      // Submission and evaluation completion are independent. A pending result
      // remains unavailable to acquire(), but a later success can admit it.
      else if (value.finished && !value.success) invalidate(value, capture_failure::evaluation_failed);
    }
    // Submission to this queue accepts metadata-only nominations and otherwise needs its fence.
    bool submitted_success(const slot &value, std::uint64_t native) {
      return value.id && !value.invalid && value.finished && value.success &&
        value.producer_submitted && value.queue == native && (value.nomination_only || value.producer_fence);
    }
    queue_progress producer_progress(const slot &value) {
      queue_progress out;
      if (const auto *owner = known_queue(value.queue)) {
        out.device_identity = owner->device_identity;
        if (!value.nomination_only && owner->fence.p) { out.completed = owner->fence->GetCompletedValue(); out.queried = true; }
      }
      return out;
    }
    // Whether another queue may read value's snapshot now
    // (native_observer::copy_readable). consumer 0 asks for completion alone.
    bool readable_elsewhere(const slot &value, std::uint64_t consumer, const queue_progress &progress,
        sunshine_queue_order::verdict *relied) {
      return progress.valid() && value.producer_fence && native_observer::copy_readable(value.retirement_unknown ? 0 : consumer,
        value.producer_fence, progress.completed, value.producer_position, relied);
    }
    // Requires mutex. The native queue of the newest acquisition (reader)
    // while its place is live (not retiring), else 0.
    std::uint64_t reader_queue() {
      if (!reader) return 0;
      for (const auto &entry : capture_queues.queues)
        if (entry && entry->cookie == reader && !entry->retiring) return reinterpret_cast<std::uint64_t>(entry->queue.p);
      return 0;
    }
    void consumer_submitted(slot &value, std::uint64_t native, std::uint64_t fence, bool signaled) {
      if (value.consumer_queue && value.consumer_queue != native) invalidate(value, capture_failure::consumer_queue_changed);
      if (!signaled) {
        invalidate(value, capture_failure::consumer_signal_failed); value.retirement_unknown = true; return;
      }
      auto found = std::find_if(value.retirements.begin(), value.retirements.end(),
        [native](const auto &point) { return point.queue == native; });
      if (found == value.retirements.end()) found = std::find_if(value.retirements.begin(), value.retirements.end(),
        [](const auto &point) { return !point.queue; });
      if (found == value.retirements.end()) {
        invalidate(value, capture_failure::consumer_capacity); value.retirement_unknown = true; return;
      }
      found->queue = native; found->value = std::max(found->value, fence);
    }
    // The runtime resets its immediate list after submitting it, so this one
    // observed submission (now followed by the queue fence) carries the read.
    void submitted_immediate(slot &value, std::uint32_t count, const native_observer::command_identity *values) {
      for (unsigned n = 0; n != count; ++n)
        if (value.pending_immediate && values[n].native_command == value.pending_immediate) value.pending_immediate = 0;
    }
    bool uses_queue(const slot &value, std::uint64_t native) {
      return value.queue == native || value.consumer_queue == native || std::any_of(value.retirements.begin(), value.retirements.end(),
        [native](const auto &point) { return point.queue == native; });
    }
    bool needs_submission_fence(const std::array<bool, slot_limit> &producers,
        const std::array<bool, slot_limit> &consumers) {
      for (unsigned i = 0; i != capture_pool.slots.size(); ++i)
        if ((!capture_pool.slots[i].nomination_only && producers[i]) || consumers[i]) return true;
      return false;
    }
    void capacity_refused(capacity_bound bound) { capacity_hits.fetch_or(bound, std::memory_order_relaxed); }
    // Requires mutex. A place for another queue: a free one, else the place of
    // the longest unused idle queue, which no capture names, which owns no
    // provider and whose signalled fence values have all completed (the
    // device's removal completes them). The idle queue registers again when it
    // next carries a copy (register_compute_producer) or presents
    // (observe_present), so no number of queues created over a session
    // exhausts the table.
    std::unique_ptr<queue_state> *free_place() {
      for (auto &entry : capture_queues.queues) if (!entry) return &entry;
      std::unique_ptr<queue_state> *idle = nullptr;
      for (auto &entry : capture_queues.queues) {
        if (entry->retiring || entry->provider_established || (idle && (*idle)->last_use <= entry->last_use)) continue;
        const auto native = reinterpret_cast<std::uint64_t>(entry->queue.p);
        bool used = false;
        for_each_capture([&](const slot &value) { used = used || (value.id && uses_queue(value, native)); });
        if (!used && (!entry->fence.p || entry->fence->GetCompletedValue() >= entry->next_fence)) idle = &entry;
      }
      return idle;
    }
    // Requires mutex. A queue's place: its device and the fence the capture
    // owner signals after the queue's submissions that carry a copy. DIRECT
    // queues register as ReShade reports them (observe_queue);
    // compute_producer also admits a COMPUTE queue, which only ever produces
    // (a copy recorded on a compute list: S22, N7).
    queue_state *register_queue(ID3D12CommandQueue *value, bool compute_producer) {
      const auto type = value->GetDesc().Type;
      if (type != D3D12_COMMAND_LIST_TYPE_DIRECT && !(compute_producer && type == D3D12_COMMAND_LIST_TYPE_COMPUTE)) {
        reason = status::unsupported_queue; return nullptr;
      }
      auto *entry = free_place();
      if (!entry) {
        capacity_refused(queue_places);
        reason = status::exhausted;
        return nullptr;
      }
      if (*entry) { entry->reset(); places_reclaimed = true; }
      auto next = std::make_unique<queue_state>();
      if (FAILED(value->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void **>(next->device.put()))) ||
          FAILED(next->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void **>(next->fence.put())))) {
        reason = status::unsupported_queue; return nullptr;
      }
      next->device_identity = device_cookie(next->device.p, true);
      if (!next->device_identity) { reason = status::unsupported_queue; return nullptr; }
      value->AddRef(); next->queue.p = value;
      next->compute_producer = type == D3D12_COMMAND_LIST_TYPE_COMPUTE;
      next->cookie = ++serial;
      next->last_use = ++capture_queues.place_clock;
      if (FAILED(value->SetPrivateData(queue_guid, sizeof(next->cookie), &next->cookie))) { reason = status::unsupported_queue; return nullptr; }
      *entry = std::move(next); return entry->get();
    }
    // Requires mutex. A COMPUTE queue that ReShade reported (or not) takes a
    // place at its first submission of a copy awaiting its producer: a copy
    // recorded on a compute list (record_impl). Without one, such a copy is
    // never submitted, and its recording's Reset discards it. So does any
    // queue whose idle place was reclaimed. While a compute queue found no
    // place (compute_unplaced), record_impl refuses compute-list copies until
    // one is free again (collect_retired, free_place).
    bool compute_producer_placed() {
      return std::any_of(capture_queues.queues.begin(), capture_queues.queues.end(),
        [](const auto &value) { return value && !value->retiring && value->compute_producer; });
    }
    queue_state *register_compute_producer(std::uint64_t native, std::uint32_t count,
        const native_observer::command_identity *values) {
      if (!compute_copies_recorded && !places_reclaimed) return nullptr;
      const auto awaits = [&](const auto &captures) {
        for (std::uint32_t n = 0; n != count; ++n) {
          const auto cookie = values[n].recording_cookie;
          if (!cookie) continue;
          for (const auto &value : captures)
            if (value.id && !value.producer_submitted && value.command == cookie) return true;
        }
        return false;
      };
      if (!awaits(capture_pool.slots) && !(capture_pool.diagnostic_slots_active && awaits(capture_pool.diagnostic_slots))) return nullptr;
      com_ptr<ID3D12CommandQueue> checked;
      if (!query_native(native, IID_ID3D12CommandQueue, checked)) return nullptr;
      auto *owner = register_queue(checked.p, true);
      if (!owner && reason == status::exhausted) compute_unplaced = true;
      return owner;
    }
    // Requires mutex. value's recording was submitted a second time: that run
    // writes its copy again, so no queue may read it any more.
    void replayed(slot &value) {
      if (!value.invalid) count_replay();
      invalidate(value, capture_failure::replay);
    }
    // Before the native ExecuteCommandLists: withdraws the copies of each
    // recording submitted before, while the storage still holds what they
    // name. A second report of the same submission finds nothing left to do.
    void submitting(std::uint32_t count, const native_observer::command_identity *values) {
      for (std::uint32_t n = 0; n != count; ++n) {
        const auto cookie = values[n].recording_cookie;
        if (!cookie) continue;
        // The game may not record or reset the list while it submits it, so
        // its state is read here without the lock.
        const auto owner = command_storage::acquire(reinterpret_cast<ID3D12Object *>(values[n].native_command), false);
        if (!owner || owner->cookie != cookie || !owner->captured) continue;
        std::lock_guard lock(mutex);
        for_each_capture([&](slot &value) {
          if (value.id && value.command == cookie && value.producer_submitted) replayed(value);
        });
      }
    }
    void submitted(std::uint64_t native, std::uint32_t count, const native_observer::command_identity *values) {
      // What another queue's read of these copies must follow.
      const auto position = native_observer::last_execute_position();
      std::lock_guard lock(mutex);
      apply_executed(native, count, values);
      auto *owner = queue(native);
      if (!owner) owner = register_compute_producer(native, count, values);
      if (!owner) return;
      native = reinterpret_cast<std::uint64_t>(owner->queue.p);
      // The copies this submission carries (producers) and reads (consumers).
      std::array<bool, slot_limit> producers{}, consumers{};
      std::array<bool, diagnostic_slot_limit> auxiliary_producers, auxiliary_consumers;
      const bool depth_used = identify_submissions(capture_pool.slots, count, values, producers, consumers);
      bool auxiliary_used = false;
      if (capture_pool.diagnostic_slots_active) {
        auxiliary_producers.fill(false); auxiliary_consumers.fill(false);
        auxiliary_used = identify_submissions(capture_pool.diagnostic_slots, count, values, auxiliary_producers, auxiliary_consumers);
      }
      if (!depth_used && !auxiliary_used) return;
      const bool needs_fence = auxiliary_used || needs_submission_fence(producers, consumers);
      const auto fence = needs_fence ? ++owner->next_fence : 0;
      // This callback runs AFTER the actual native ExecuteCommandLists. Signal
      // therefore follows the copied/consumed pixels on this queue.
      const bool signaled = !needs_fence || SUCCEEDED(owner->queue->Signal(owner->fence.p, fence));
      const auto mark = [&](auto &captures, const auto &produced, const auto &consumed) {
        for (unsigned i = 0; i != captures.size(); ++i) {
          auto &value = captures[i];
          if (produced[i]) {
            producer_submitted(value, native, value.nomination_only ? 0 : fence, value.nomination_only || signaled);
            value.producer_position = position;
            accept_compute_copy(value);
          }
          if (consumed[i]) {
            consumer_submitted(value, native, fence, signaled);
            // Keep the recording reference until Reset/destroy. A legal replay of
            // an unchanged command list can consume this texture again.
            submitted_immediate(value, count, values);
          }
        }
      };
      mark(capture_pool.slots, producers, consumers);
      if (auxiliary_used) mark(capture_pool.diagnostic_slots, auxiliary_producers, auxiliary_consumers);
    }
    // Requires mutex. The retired slots' storage moves to discard.
    void collect_retired(std::vector<std::shared_ptr<texture_reference>> &discard) {
      for (auto &owner : capture_queues.queues) {
        if (!owner || !owner->retiring) continue;
        const auto native = reinterpret_cast<std::uint64_t>(owner->queue.p);
        const bool removed = FAILED(owner->device->GetDeviceRemovedReason());
        bool retained = false;
        for_each_capture([&](auto &value) {
          if (value.id && uses_queue(value, native)) {
            if (removed || reclaimable(value)) {
              retire_storage(discard, value.texture);
              value = {};
            } else retained = true;
          }
        });
        if (!retained) {
          owner.reset();
          compute_unplaced = false;
        }
      }
      collect_diagnostics(discard);
    }
  }
  namespace {
    void raise_execution(queue_execution &entry, std::uint64_t newest) {
      std::atomic_ref<std::uint64_t> value(entry.newest);
      auto seen = value.load(std::memory_order_relaxed);
      while (seen < newest && !value.compare_exchange_weak(seen, newest, std::memory_order_relaxed)) {}
    }
    queue_execution *find_queue_execution(std::uint64_t queue) {
      for (std::size_t i = 0; i != capture_queues.queue_execution_count; ++i)
        if (capture_queues.queue_executions[i].queue == queue) return &capture_queues.queue_executions[i];
      return nullptr;
    }
    void note_queue_execution(std::uint64_t queue, std::uint64_t newest) {
      if (!queue) return;
      AcquireSRWLockShared(&capture_queues.queue_execution_lock);
      auto *known = find_queue_execution(queue);
      if (known) raise_execution(*known, newest);
      ReleaseSRWLockShared(&capture_queues.queue_execution_lock);
      if (known) return;
      AcquireSRWLockExclusive(&capture_queues.queue_execution_lock);
      auto *entry = find_queue_execution(queue);
      if (!entry) {
        if (capture_queues.queue_execution_count != capture_queues.queue_executions.size()) entry = &capture_queues.queue_executions[capture_queues.queue_execution_count++];
        else {
          entry = &capture_queues.queue_executions.front();
          for (auto &value : capture_queues.queue_executions) if (value.newest < entry->newest) entry = &value;
        }
        *entry = {queue, 0};
      }
      entry->newest = std::max(entry->newest, newest);
      ReleaseSRWLockExclusive(&capture_queues.queue_execution_lock);
    }
    void forget_queue_execution(std::uint64_t queue) {
      if (!queue) return;
      AcquireSRWLockExclusive(&capture_queues.queue_execution_lock);
      if (auto *entry = find_queue_execution(queue)) {
        *entry = capture_queues.queue_executions[--capture_queues.queue_execution_count];
        capture_queues.queue_executions[capture_queues.queue_execution_count] = {};
      }
      ReleaseSRWLockExclusive(&capture_queues.queue_execution_lock);
    }
    void observed_submission(std::uint64_t queue, std::uint32_t count, const native_observer::command_identity *values) {
      submitted(queue, count, values);
      // ReShade resets its own list right after submitting it: the submitted
      // recording ends and the next one begins. Any other list with a
      // recording is the game's (game_executions).
      bool game = false;
      for (std::uint32_t i = 0; i != count; ++i)
        if (runtime_list(values[i].native_command))
          try { lifecycle_recording(values[i].native_command, list_event::reset); } catch (...) {}
        else if (values[i].recording_cookie) game = true;
      if (game) note_queue_execution(queue, capture_queues.game_execution_count.fetch_add(1, std::memory_order_acq_rel) + 1);
    }
  }
  void observe_queue(std::uint64_t native) {
    if (!requested.load() || !native) return;
    com_ptr<ID3D12CommandQueue> checked;
    if (!query_native(native, IID_ID3D12CommandQueue, checked)) { reason = status::unsupported_queue; return; }
    native = reinterpret_cast<std::uint64_t>(checked.p);
    native_observer::observe_queue(native);
    pooled_storage discard;
    std::lock_guard lock(mutex);
    collect_retired(discard);
    if (queue(native)) return;
    register_queue(reinterpret_cast<ID3D12CommandQueue *>(native), false);
  }
  void retire_queue(std::uint64_t native) {
    pooled_storage discard;
    forget_runtime_list(0, native);
    std::lock_guard lock(mutex);
    if (auto *owner = queue(native)) {
      owner->retiring = true;
      native = reinterpret_cast<std::uint64_t>(owner->queue.p);
      for_each_capture([&](auto &value) {
        if (!uses_queue(value, native)) return;
        invalidate(value, capture_failure::queue_retired);
        // The runtime's immediate list is destroyed with its queue; an
        // unsubmitted read can no longer execute.
        if (value.consumer_queue == native) value.pending_immediate = 0;
      });
    }
    collect_retired(discard);
    // Its newest game execution goes with it, freeing that entry.
    forget_queue_execution(native);
  }
}
