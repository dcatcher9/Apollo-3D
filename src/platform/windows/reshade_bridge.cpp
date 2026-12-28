// SPDX-License-Identifier: GPL-3.0-only
#include "game3d_text_hook.h"
#include "game3d_win32_util.h"
#include "reshade_bridge.h"

#include "src/logging.h"
#include "src/reshade_bridge_protocol.h"
#include "src/reshade_bridge_strength.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <wrl/client.h>

namespace platf::reshade_bridge {
  namespace {
    namespace wire = ::reshade_bridge;
    using Microsoft::WRL::ComPtr;

    using game3d::win32::handle_t;

    LONG read32(std::uint32_t &value) {
      return InterlockedCompareExchange(reinterpret_cast<volatile LONG *>(&value), 0, 0);
    }

    std::uint64_t read64(std::uint64_t &value) {
      return static_cast<std::uint64_t>(InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&value), 0, 0));
    }

    // What the add-on is asked for at a depth setting. It takes a strength from 1.5 to 3.5. Any
    // other value asks for nothing, and the game would show its own strength, which is more than
    // the smallest one. Settings under 3.75 percent therefore stay at the smallest.
    constexpr float strength_per_percent = 2.0f / 5.0f;
    constexpr int volume_percent = 100;

    std::uint32_t strength_milli(const stereo_depth::setting_t setting) {
      return wire::strength_as_milli(std::clamp(
        setting.total() * strength_per_percent,
        wire::consumer_strength_minimum_milli * 0.001f,
        wire::consumer_strength_maximum_milli * 0.001f
      ));
    }

    bool claim(wire::slot_t &slot, std::uint64_t generation, wire::slot_state from, wire::slot_state to) {
      const auto expected = wire::slot_control(generation, from);
      return static_cast<std::uint64_t>(InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&slot.control), static_cast<LONG64>(wire::slot_control(generation, to)), static_cast<LONG64>(expected))) == expected;
    }

    bool snapshot(wire::shared_state_t &shared, wire::metadata_t &metadata, std::uint32_t *sequence = nullptr) {
      const auto before = read32(shared.metadata_sequence);
      if (before & 1) {
        return false;
      }
      std::memcpy(&metadata, &shared.metadata, sizeof(metadata));
      MemoryBarrier();
      if (sequence) {
        *sequence = static_cast<std::uint32_t>(before);
      }
      return before == read32(shared.metadata_sequence);
    }

    // Maps the whole export section of a process: an add-on of another protocol created its own size.
    wire::shared_state_t *open_export(DWORD process_id, handle_t &mapping) {
      const auto name = std::wstring(wire::mapping_prefix) + std::to_wstring(process_id);
      mapping.reset(OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str()));
      return mapping.get() ? static_cast<wire::shared_state_t *>(MapViewOfFile(mapping.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0)) : nullptr;
    }

    // The header every protocol begins with, read before anything else.
    struct header_t {
      std::uint32_t shared_bytes;
      std::uint64_t signature;
      std::uint32_t protocol;
      bool same;  // wire::same_protocol, with the whole layout in the section.
    };

    header_t read_header(wire::shared_state_t &shared) {
      header_t header {static_cast<std::uint32_t>(read32(shared.shared_bytes)), read64(shared.metadata.signature), static_cast<std::uint32_t>(read32(shared.metadata.protocol_version)), false};
      MEMORY_BASIC_INFORMATION region {};
      header.same = VirtualQuery(&shared, &region, sizeof(region)) == sizeof(region) && region.RegionSize >= sizeof(shared) &&
                    wire::same_protocol(header.shared_bytes, header.signature, header.protocol, static_cast<std::uint32_t>(read32(shared.metadata.metadata_bytes)));
      return header;
    }

    wire::own_stereo_e read_own_stereo(wire::shared_state_t &shared) {
      return wire::own_stereo_from(static_cast<std::uint32_t>(read32(shared.own_stereo)));
    }

    using game3d::win32::process_creation_time;

    std::chrono::steady_clock::time_point frame_time(std::uint64_t qpc) {
      LARGE_INTEGER now {}, frequency {};
      const auto steady_now = std::chrono::steady_clock::now();
      if (!QueryPerformanceCounter(&now) || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 || qpc == 0 || qpc > static_cast<std::uint64_t>(now.QuadPart)) {
        return steady_now;
      }
      const auto elapsed = std::chrono::duration<double>(
        static_cast<double>(static_cast<std::uint64_t>(now.QuadPart) - qpc) / static_cast<double>(frequency.QuadPart)
      );
      return steady_now - std::chrono::duration_cast<std::chrono::steady_clock::duration>(elapsed);
    }
  }  // namespace

  ::reshade_bridge::window_owner::chain_t query_window_physical(std::uint64_t window) {
    const auto previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ::reshade_bridge::window_owner::chain_t chain;
    if (previous && AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
      chain = ::reshade_bridge::window_owner::query(reinterpret_cast<HWND>(static_cast<std::uintptr_t>(window)));
    }
    if (previous) {
      SetThreadDpiAwarenessContext(previous);
    }
    return chain;
  }

  std::optional<wire::own_stereo_e> own_stereo(std::uint32_t process_id, std::uint64_t creation_time) {
    handle_t mapping;
    auto *shared = open_export(process_id, mapping);
    if (!shared) {
      return std::nullopt;
    }
    // Every publication writes the same start time, so it needs no snapshot.
    const bool answers = read_header(*shared).same && read64(shared->metadata.producer_creation_time) == creation_time;
    const auto said = answers ? std::optional(read_own_stereo(*shared)) : std::nullopt;
    UnmapViewOfFile(shared);
    return said;
  }

  class receiver_t::impl_t {
    // A replaced slot whose conversion reads may still be running on the GPU: it returns to free
    // once the read fence completes `fence_value`, if it is still that frame of that connection.
    struct retiring_t {
      bool active = false;
      std::uint64_t sequence = 0, generation = 0, nonce = 0;
      std::uint64_t fence_value = 0;
    };

  public:
    impl_t(ID3D11Device *device, ID3D11DeviceContext *context, observer_t observe, window_query_t query_window):
        device_(device),
        context_(context),
        observe_(std::move(observe)),
        query_window_(query_window ? std::move(query_window) : window_query_t {query_window_physical}) {
      ComPtr<IDXGIDevice> dxgi_device;
      ComPtr<IDXGIAdapter> adapter;
      DXGI_ADAPTER_DESC desc {};
      if (device && context && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device5_))) && SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context4_))) &&
          SUCCEEDED(device5_->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&retire_fence_))) && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device))) &&
          SUCCEEDED(dxgi_device->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc))) {
        std::memcpy(&adapter_luid_, &desc.AdapterLuid, sizeof(adapter_luid_));
        supported_ = true;
        retire_event_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        retire_wait_ = retire_event_.get() ? CreateThreadpoolWait(&impl_t::on_reads_completed, this, nullptr) : nullptr;
        if (!retire_wait_) {
          BOOST_LOG(warning) << "ReShade SBS: cannot wait on the receiver's read fence (error " << GetLastError() << "); replaced export slots return at the next conversion instead.";
        }
      } else {
        BOOST_LOG(warning) << "ReShade SBS requires D3D11 shared NT textures and shared fences on the capture adapter.";
      }
    }

    ~impl_t() {
      // Cancels the read-completion wait: no callback runs once it returns.
      detach();
      if (retire_wait_) {
        CloseThreadpoolWait(retire_wait_);
      }
      if (wait_) {
        disarm_wake();
        // A callback already running finishes here; none starts after the wait is cleared.
        WaitForThreadpoolWaitCallbacks(wait_, TRUE);
        CloseThreadpoolWait(wait_);
      }
    }

    std::optional<frame_t> poll(RECT source, int width, int height) {
      auto frame = poll_frame(source, width, height);
      if (frame) {
        // The caller may read the returned frame again: reads_recorded() must follow.
        held_reads_ended_ = false;
        arm_wake();
      }
      return frame;
    }

    std::optional<source_status_t> status(RECT source, int width, int height) {
      if (nonce_) {
        // A status observer is never the producer's consumer.
        detach();
      }
      if (!connect(source, width, height)) {
        return std::nullopt;
      }
      wire::metadata_t metadata;
      // Without a consumer the producer publishes its source (generation zero) while it renders
      // for the foreground window, and its bare identity once it stops.
      if (!snapshot(*shared_, metadata) || identify(metadata) != identity_e::matches || !wire::valid_source_metadata(metadata) || metadata.adapter_luid != adapter_luid_) {
        return std::nullopt;
      }
      const auto placement = wire::place_output(metadata.packed_width, metadata.packed_height, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
      report_fit(metadata, placement, width, height);
      if (placement.fit == wire::output_fit::refused) {
        return std::nullopt;
      }
      return source_status_t {metadata.producer_pid, metadata.producer_creation_time, metadata.generation};
    }

    void set_depth(const stereo_depth::setting_t setting) {
      strength_milli_ = strength_milli(setting);
      volume_word_ = wire::encode_volume(volume_percent);
      // A live request, read by the producer for the nonce strength_nonce names. That is this
      // receiver's from its declaration on; one that has been replaced leaves the other's alone.
      if (shared_ && nonce_) {
        wire::update_strength(*shared_, {nonce_, strength_milli_, volume_word_});
      }
    }

    void set_stream_pq(bool stream_pq) {
      const auto capabilities = wire::consumer_accepts_pq | (stream_pq ? wire::consumer_stream_pq : 0u);
      if (capabilities == capabilities_) {
        return;
      }
      capabilities_ = capabilities;
      if (nonce_) {
        // The producer honours capabilities only for the nonce they were written with.
        detach();
      }
    }

    void set_frame_wake(std::function<void()> wake) {
      if (wait_) {
        disarm_wake();
        // The callback reads wake_; replace it only once no callback can still be running.
        WaitForThreadpoolWaitCallbacks(wait_, TRUE);
      }
      wake_ = std::move(wake);
      if (!wake_ || wait_) {
        return;
      }
      wake_event_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
      wait_ = wake_event_.get() ? CreateThreadpoolWait(&impl_t::on_fence_advanced, this, nullptr) : nullptr;
      if (!wait_) {
        BOOST_LOG(warning) << "ReShade SBS: cannot wait on the export fence (error " << GetLastError() << "); polling at stream cadence instead.";
        wake_ = {};
      }
    }

    bool frame_wake_active() const {
      return wait_ && wake_ && cached_ && wake_generation_ != 0 && wake_generation_ == metadata_.generation && wake_armed_.load(std::memory_order_acquire);
    }

    bool frame_held() const {
      return cached_.has_value();
    }

    bool frame_pending() const {
      // Unattached, nothing here can change: captures and keepalives call poll(), and connect()
      // attaches from there on its own schedule.
      if (!shared_) {
        return false;
      }
      // A request whose declaration another receiver replaced is sent again by the next poll.
      if (static_cast<std::uint32_t>(read32(shared_->metadata_sequence)) != observed_metadata_sequence_ || read64(shared_->consumer_nonce) != nonce_ || (nonce_ && read64(shared_->capability_nonce) != nonce_) || WaitForSingleObject(process_.get(), 0) != WAIT_TIMEOUT) {
        return true;
      }
      // No acknowledged generation is open: its publication is the next change.
      if (!ready_fence_) {
        return false;
      }
      const auto completed = ready_fence_->GetCompletedValue();
      if (completed == UINT64_MAX) {
        return true;
      }
      const auto newest = cached_ ? cached_->sequence : 0;
      for (std::uint32_t i = 0; i < wire::slot_count; ++i) {
        auto &slot = shared_->slots[i];
        if (static_cast<int>(i) != held_slot_ && read64(slot.control) == wire::slot_control(metadata_.generation, wire::slot_state::ready)) {
          const auto sequence = read64(slot.sequence);
          if (sequence > newest && sequence <= completed) {
            return true;
          }
        }
      }
      return false;
    }

    void retire() {
      retire_slots();
    }

    // Signals the read fence after every read of the held slot recorded so far, so the claim that
    // replaces it can prove those reads complete without signalling (and waiting for) a new value.
    void reads_recorded() {
      if (held_slot_ < 0) {
        return;
      }
      held_reads_value_ = signal_reads();
      held_reads_ended_ = held_reads_value_ != 0;
    }

    receiver_t::wake_counts_t take_wake_counts() {
      // Only diagnostics take the counts, and their first call starts the window. Until then
      // neither the claim nor the fence callback times wakes, so no claim takes wake_lock_.
      wake_timing_.store(true, std::memory_order_relaxed);
      return {
        std::exchange(claims_, 0),
        wakes_.exchange(0, std::memory_order_relaxed),
        std::exchange(claims_before_wake_, 0),
        std::exchange(claims_after_wake_, 0),
        std::exchange(wake_to_claim_total_, {}),
        std::exchange(wake_to_claim_max_, {}),
      };
    }

  private:
    // Foreground ownership, the shared mapping and a live producer process: the prerequisites of
    // both a consumer connection and a status observation.
    bool connect(RECT source, int width, int height) {
      if (!supported_ || width <= 0 || height <= 0 || source.right <= source.left || source.bottom <= source.top) {
        return false;
      }
      const auto observation = observe_();
      const foreground_window::rect_t expected {source.left, source.top, source.right, source.bottom};
      if (observation.status != foreground_window::status_e::ok || observation.client_screen_rect != expected || observation.process_id == 0 || observation.window == 0) {
        detach();
        return false;
      }
      // A child swapchain window must cover exactly this source (identify()).
      source_ = {source.left, source.top, source.right, source.bottom};
      if (pid_ != observation.process_id || window_ != observation.window) {
        detach();
        pid_ = observation.process_id;
        window_ = observation.window;
      }
      if (!shared_) {
        const auto now = std::chrono::steady_clock::now();
        if (now < next_attach_) {
          return false;
        }
        next_attach_ = now + std::chrono::milliseconds(250);
        if (!attach()) {
          return false;
        }
      }
      if (WaitForSingleObject(process_.get(), 0) != WAIT_TIMEOUT) {
        detach();
        return false;
      }
      return true;
    }

    std::optional<frame_t> poll_frame(RECT source, int width, int height) {
      if (!supported_ || !retire_slots() || !connect(source, width, height)) {
        return std::nullopt;
      }

      wire::metadata_t metadata;
      if (!snapshot(*shared_, metadata, &observed_metadata_sequence_)) {
        // A resize/disable is in progress. Never present a retained frame across a generation.
        cached_.reset();
        return std::nullopt;
      }
      // The host converts this program: its export is asked for again only when its own 3D is shown.
      if (const auto said = read_own_stereo(*shared_); said != wire::own_stereo_e::unsaid && said != wire::own_stereo_e::shown && game3d::text_hook::converted(pid_, process_creation_)) {
        withdraw();
        return std::nullopt;
      }
      if (const auto identity = identify(metadata); identity != identity_e::matches) {
        // A child swapchain window that stops owning the source (re-parented, resized, hidden,
        // overlapped) withdraws the request, so the producer stops packing stereo for it.
        if (identity == identity_e::refused_child) {
          withdraw();
        } else if (metadata.window == 0) {
          // The bare identity: the producer stopped exporting, and its next export opens a new
          // generation. The ring goes, with any frame in it that was never claimed.
          reset_resources();
        } else {
          cached_.reset();
        }
        return std::nullopt;
      }
      // Fullscreen may scale the game's raster to a different desktop extent. Window coverage
      // proves ownership above. Eyes authored at another size are scaled by the consumer's
      // linear sampling, and eyes of another aspect are fitted into each output eye
      // (wire::place_output); only a fit too small to use stays unavailable. Whenever the
      // snapshot describes a source, with a consumer or not, that is decided before any ring is
      // requested: no nonce is written for it, and a live connection that stops fitting is
      // withdrawn, so the producer neither allocates a ring nor packs stereo for a stream that
      // cannot show it.
      // A game on another adapter can never be read here (the slots are opened on this device),
      // so no ring is requested for it either; it is named once per producer.
      if (wire::valid_source_metadata(metadata) && metadata.adapter_luid != adapter_luid_) {
        if (mismatched_pid_ != pid_ || mismatched_creation_ != process_creation_) {
          mismatched_pid_ = pid_;
          mismatched_creation_ = process_creation_;
          BOOST_LOG(warning) << "ReShade SBS: the game in process " << pid_
                             << " renders on a different graphics adapter than this stream's encoder; its Game 3D export cannot be shared, so its own 3D is not shown."
                                " Run the game on the adapter that drives the streamed display.";
        }
        withdraw();
        return std::nullopt;
      }
      if (wire::valid_source_metadata(metadata)) {
        const auto placement = wire::place_output(metadata.packed_width, metadata.packed_height, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
        report_fit(metadata, placement, width, height);
        if (placement.fit == wire::output_fit::refused) {
          withdraw();
          return std::nullopt;
        }
      }
      const auto requested = nonce_ ? read64(shared_->consumer_nonce) : 0;
      if (nonce_ && requested != 0 && requested != nonce_) {
        // A replacement converter owns the connection now. Do not fight it by writing again.
        cached_.reset();
        return std::nullopt;
      }
      // A request is sent again, under a new nonce, when the connection has no receiver (the
      // converter that replaced this one detached) or when another receiver's declaration
      // replaced this one's before the producer answered it (two requests interleaved): the
      // producer answers only the nonce its declaration names, so this request never would be.
      if (!nonce_ || requested == 0 ||
          (metadata.accepted_consumer_nonce != nonce_ &&
           (read64(shared_->capability_nonce) != nonce_ || read64(shared_->strength_nonce) != nonce_))) {
        if (nonce_) {
          reset_resources();
        }
        if (std::chrono::steady_clock::now() < next_request_) {
          // The last ring could not be opened (open_resources): ask again later, not per poll.
          nonce_ = 0;
          return std::nullopt;
        }
        nonce_ = game3d::win32::unique_id();
        // Capabilities and protocol first, then their nonce, then the request itself (full
        // barriers). A producer trusts them only for the nonce they name, so it never applies
        // them to another consumer's request, and answers only a consumer of its own protocol.
        wire::declare_strength(*shared_, {nonce_, strength_milli_, volume_word_});
        InterlockedExchange(reinterpret_cast<volatile LONG *>(&shared_->consumer_capabilities), static_cast<LONG>(capabilities_));
        InterlockedExchange(reinterpret_cast<volatile LONG *>(&shared_->consumer_protocol), static_cast<LONG>(wire::version));
        InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&shared_->capability_nonce), static_cast<LONG64>(nonce_));
        InterlockedExchange64(reinterpret_cast<volatile LONG64 *>(&shared_->consumer_nonce), static_cast<LONG64>(nonce_));
        return std::nullopt;
      }
      if (metadata.accepted_consumer_nonce != nonce_ || !wire::valid_metadata(metadata) || metadata.adapter_luid != adapter_luid_) {
        cached_.reset();
        return std::nullopt;
      }
      if (metadata.generation != metadata_.generation) {
        reset_resources();
        if (!open_resources(metadata)) {
          // The producer publishes its next state before it closes a ring's handles: a ring that
          // ended meanwhile is no failure, and the next poll reads what replaced it.
          wire::metadata_t current;
          if (!snapshot(*shared_, current) || current.generation != metadata.generation) {
            return std::nullopt;
          }
          // The request is withdrawn so the producer stops packing for a ring this device
          // cannot open, and repeated after a pause instead of on every poll.
          BOOST_LOG(warning) << "ReShade SBS: cannot open the Game 3D export of process " << pid_ << " (generation "
                             << metadata.generation << ", " << metadata.packed_width << 'x' << metadata.packed_height
                             << ", format " << metadata.dxgi_format << "); its own 3D is not shown, retrying in 2 s.";
          withdraw();
          next_request_ = std::chrono::steady_clock::now() + std::chrono::seconds(2);
          return std::nullopt;
        }
        metadata_ = metadata;
        const char *transfer_name = "sRGB SDR";
        if (metadata.color_transfer == wire::transfer::scrgb) {
          transfer_name = "linear scRGB HDR";
        } else if (metadata.color_transfer == wire::transfer::pq) {
          transfer_name = "PQ HDR10";
        }
        BOOST_LOG(info) << "ReShade SBS connected: process " << pid_ << ", " << width << 'x' << height
                        << ", " << transfer_name << ", protocol " << metadata.protocol_version
                        << ", generation " << metadata.generation << '.';
      } else if (std::memcmp(&metadata, &metadata_, sizeof(metadata)) != 0) {
        // Resource identity, color and dimensions are immutable within an acknowledged generation.
        cached_.reset();
        return std::nullopt;
      }
      int selected = -1;
      std::uint64_t sequence = 0;
      std::uint64_t qpc = 0;
      float ui_parallax_uv = 0.0f;
      bool cursor_plane_valid = false;
      // A lost claim, or a slot the producer reused between the fence read and the claim,
      // means the producer moved on to a newer completed frame (it reuses a ready slot only
      // then): rescan for that frame instead of converting the held one again. Each failed
      // attempt needs a newer publication, so the ring size bounds the retries.
      for (std::uint32_t attempt = 0; attempt < wire::slot_count && selected < 0; ++attempt) {
        const auto completed = ready_fence_->GetCompletedValue();
        if (completed == UINT64_MAX) {
          reset_resources();
          return std::nullopt;
        }
        int candidate = -1;
        std::uint64_t newest = cached_ ? cached_->sequence : 0;
        for (std::uint32_t i = 0; i < wire::slot_count; ++i) {
          auto &slot = shared_->slots[i];
          if (static_cast<int>(i) == held_slot_) {
            continue;
          }
          if (read64(slot.control) == wire::slot_control(metadata_.generation, wire::slot_state::ready)) {
            const auto slot_sequence = read64(slot.sequence);
            if (slot_sequence > newest && slot_sequence <= completed) {
              candidate = static_cast<int>(i);
              newest = slot_sequence;
            }
          }
        }
        if (candidate < 0) {
          return cached_;
        }
        auto &slot = shared_->slots[candidate];
        if (!claim(slot, metadata_.generation, wire::slot_state::ready, wire::slot_state::reading)) {
          continue;
        }
        const auto candidate_sequence = read64(slot.sequence);
        qpc = read64(slot.qpc);
        cursor_plane_valid = wire::read_ui_parallax(metadata_.protocol_version, slot, ui_parallax_uv);
        // Capture all slot fields before validating their generation. Replacement resets
        // the mapped slots, so reading a field after this check could mix generations.
        wire::metadata_t current;
        if (!snapshot(*shared_, current) || current.generation != metadata_.generation || current.accepted_consumer_nonce != nonce_ || read64(shared_->consumer_nonce) != nonce_) {
          cached_.reset();
          // Retiring generations own their old state; a new nonce creates fresh resources.
          return std::nullopt;
        }
        if (candidate_sequence == 0 || candidate_sequence > ready_fence_->GetCompletedValue() || (cached_ && candidate_sequence <= cached_->sequence)) {
          claim(slot, metadata_.generation, wire::slot_state::reading, wire::slot_state::ready);
          continue;
        }
        selected = candidate;
        sequence = candidate_sequence;
      }
      if (selected < 0) {
        return cached_;
      }
      auto &slot = shared_->slots[selected];
      if (!cursor_plane_valid) {
        // Retain the previous texture and its plane together. A malformed new frame must
        // neither move its cursor nor keep an unusable slot at the head of the ready ring.
        claim(slot, metadata_.generation, wire::slot_state::reading, wire::slot_state::free);
        return cached_;
      }
      // Conversion reads the shared slot directly; it stays `reading` while it is the newest
      // frame, so repeat conversions keep their exact pixels. Every earlier read of the
      // previously held slot is already recorded on this context, so a read-fence value
      // signalled after them covers all of them: the one reads_recorded() signalled, or a new one
      // when the frame was polled again since. The slot returns to the producer once that value
      // completes, right here when it already has, otherwise when the GPU completes it.
      if (held_slot_ >= 0) {
        const auto reads_value = held_reads_ended_ ? held_reads_value_ : signal_reads();
        retire_slot(held_slot_, {true, held_sequence_, metadata_.generation, nonce_, reads_value});
      }
      held_reads_ended_ = false;
      held_reads_value_ = 0;
      held_slot_ = selected;
      held_sequence_ = sequence;
      ++claims_;
      if (woken_completed_.load(std::memory_order_relaxed) < sequence) {
        ++claims_before_wake_;
      } else if (wake_timing_.load(std::memory_order_relaxed)) {
        record_claim_after_wake(sequence);
      }
      const auto transfer = metadata_.color_transfer == wire::transfer::scrgb ? transfer_e::scrgb :
                            metadata_.color_transfer == wire::transfer::pq    ? transfer_e::pq :
                                                                                transfer_e::srgb;
      cached_ = frame_t {
        .texture = textures_[selected].Get(),
        .view = views_[selected].Get(),
        .linear = transfer == transfer_e::scrgb,
        .transfer = transfer,
        .timestamp = frame_time(qpc),
        .sequence = sequence,
        .producer_process_id = metadata_.producer_pid,
        .producer_creation_time = metadata_.producer_creation_time,
        .resource_generation = metadata_.generation,
        .ui_parallax_uv = ui_parallax_uv,
      };
      return cached_;
    }

  private:
    // Names a size mismatch once per generation and requested output. Without it an
    // incompatible game resolution silently keeps the game's own 3D out of the stream.
    void report_fit(const wire::metadata_t &metadata, const wire::output_placement_t &placement, int width, int height) {
      if (placement.fit == wire::output_fit::exact || (metadata.generation == reported_generation_ &&
            width == reported_width_ && height == reported_height_)) {
        return;
      }
      reported_generation_ = metadata.generation;
      reported_width_ = width;
      reported_height_ = height;
      const auto game_width = metadata.packed_width / 2, stream_width = static_cast<std::uint32_t>(width) / 2;
      if (placement.fit == wire::output_fit::scaled) {
        BOOST_LOG(info) << "ReShade SBS: game eyes " << game_width << 'x' << metadata.packed_height
                        << " are scaled to the stream's " << stream_width << 'x' << height
                        << " eyes. Run the game at " << stream_width << 'x' << height << " for native sharpness.";
      } else if (placement.fit == wire::output_fit::fitted) {
        const auto &eye = placement.eye;
        BOOST_LOG(info) << "ReShade SBS: game eyes " << game_width << 'x' << metadata.packed_height
                        << " are fitted into the stream's " << stream_width << 'x' << height << " eyes at "
                        << eye.width << 'x' << eye.height << "+" << eye.x << "+" << eye.y
                        << (eye.width < stream_width ? " (pillarboxed" : " (letterboxed")
                        << ", different aspect ratio). Run the game at " << stream_width << 'x' << height
                        << " to fill the stream.";
      } else {
        BOOST_LOG(warning) << "ReShade SBS: game eyes " << game_width << 'x' << metadata.packed_height
                           << " cannot fill the stream's " << stream_width << 'x' << height
                           << " eyes: an undistorted fit would cover less than half of each eye (or the raster is too small or odd); its own 3D is not shown. Run the game at "
                           << stream_width << 'x' << height << " or set the stream resolution to "
                           << game_width << 'x' << metadata.packed_height << '.';
      }
    }

    // The foreground producer's identity, and its swapchain window: the foreground window itself,
    // or a child of it that owns the captured source exactly (window_owner, rechecked on every
    // call: re-parenting, resizing, hiding or an overlapping sibling refuses it). Another
    // top-level window, or none, is a mismatch as before.
    enum class identity_e {
      matches,
      mismatch,
      refused_child,
    };

    identity_e identify(const wire::metadata_t &metadata) {
      namespace owner = ::reshade_bridge::window_owner;
      if (metadata.signature != wire::magic || metadata.protocol_version != wire::version ||
          metadata.metadata_bytes != sizeof(wire::metadata_t) || metadata.producer_pid != pid_ ||
          metadata.producer_creation_time != process_creation_ || metadata.window == 0) {
        return identity_e::mismatch;
      }
      if (metadata.window == window_) {
        return identity_e::matches;
      }
      const auto verdict = owner::classify(query_window_(metadata.window), window_, pid_, source_);
      if (verdict == owner::verdict::not_child) {
        // Also a window that no longer exists: not a refused child, so the request is kept.
        return identity_e::mismatch;
      }
      report_child(metadata.window, verdict);
      return verdict == owner::verdict::owner ? identity_e::matches : identity_e::refused_child;
    }

    // Names a child swapchain window's verdict when it changes, at most every 5 s (a later call
    // names the latest verdict); the line counts the changes it summarises.
    void report_child(std::uint64_t window, ::reshade_bridge::window_owner::verdict verdict) {
      namespace owner = ::reshade_bridge::window_owner;
      if (window != child_report_.window || verdict != child_report_.verdict) {
        child_report_.window = window;
        child_report_.verdict = verdict;
        ++child_report_.changes;
        child_report_.pending = true;
      }
      const auto now = std::chrono::steady_clock::now();
      if (!child_report_.pending || now < child_report_.next_log) {
        return;
      }
      child_report_.pending = false;
      child_report_.next_log = now + std::chrono::seconds(5);
      const auto changes = std::exchange(child_report_.changes, 0u);
      if (verdict == owner::verdict::owner) {
        BOOST_LOG(info) << "ReShade SBS: process " << pid_ << " presents to window 0x" << std::hex << window << ", a child of the foreground window 0x"
                        << window_ << std::dec << " that covers the captured source exactly; using its export (changes=" << changes << ").";
      } else {
        BOOST_LOG(warning) << "ReShade SBS: process " << pid_ << " presents to window 0x" << std::hex << window << " under the foreground window 0x"
                           << window_ << std::dec << ", which does not own the captured source (child=" << owner::verdict_name(verdict)
                           << ", changes=" << changes << "); its own 3D is not shown.";
      }
    }

    bool attach() {
      process_.reset(OpenProcess(PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid_));
      if (!process_.get() || !(process_creation_ = process_creation_time(process_.get()))) {
        return false;
      }
      auto *view = open_export(pid_, mapping_);
      if (!view) {
        return false;
      }
      const auto header = read_header(*view);
      if (header.same) {
        shared_ = view;
        return true;
      }
      UnmapViewOfFile(view);
      // A mapping still being initialised (zero) is retried quietly. Any published header of
      // another protocol is refused by name, once per producer: its layout is never read.
      if (header.shared_bytes != 0 && header.signature == wire::magic && (refused_pid_ != pid_ || refused_creation_ != process_creation_)) {
        refused_pid_ = pid_;
        refused_creation_ = process_creation_;
        BOOST_LOG(warning) << "ReShade SBS: the Game 3D add-on in process " << pid_ << " speaks export protocol " << header.protocol
                           << " (" << header.shared_bytes << "-byte mapping); this host speaks protocol " << wire::version << " ("
                           << sizeof(wire::shared_state_t) << " bytes, " << wire::slot_count
                           << " export slots). Install the add-on of this Sunshine 3D release and restart the game; until then its own 3D is not shown.";
      }
      return false;
    }

    bool open_resources(const wire::metadata_t &metadata) {
      const auto duplicate = [this](std::uint64_t source) -> HANDLE {
        HANDLE copy = nullptr;
        if (!DuplicateHandle(process_.get(), reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(source)), GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
          return nullptr;
        }
        return copy;
      };
      handle_t fence(duplicate(metadata.ready_fence_handle));
      if (!fence.get() || FAILED(device5_->OpenSharedFence(fence.get(), IID_PPV_ARGS(&ready_fence_)))) {
        return false;
      }
      D3D11_TEXTURE2D_DESC desc {};
      for (std::uint32_t i = 0; i < wire::slot_count; ++i) {
        handle_t texture(duplicate(metadata.texture_handles[i]));
        if (!texture.get() || FAILED(device5_->OpenSharedResource1(texture.get(), IID_PPV_ARGS(&textures_[i])))) {
          reset_resources();
          return false;
        }
        textures_[i]->GetDesc(&desc);
        if (desc.Width != metadata.packed_width || desc.Height != metadata.packed_height || desc.Format != static_cast<DXGI_FORMAT>(metadata.dxgi_format) || desc.MipLevels != 1 || desc.ArraySize != 1 || desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality != 0 || FAILED(device_->CreateShaderResourceView(textures_[i].Get(), nullptr, &views_[i]))) {
          reset_resources();
          return false;
        }
      }
      return true;
    }

    // Signals the read fence after every read recorded so far on the context, and submits it
    // (the encoder would submit the conversion next anyway; neither side waits for the GPU).
    // Returns the value, or 0 when the device could not signal it.
    std::uint64_t signal_reads() {
      if (FAILED(context4_->Signal(retire_fence_.Get(), retire_value_ + 1))) {
        return 0;
      }
      context_->Flush();
      return ++retire_value_;
    }

    // Returns a replaced slot to the producer once the reads before `entry.fence_value` have
    // completed: at once when they have, otherwise on the thread pool when the GPU completes that
    // value, whatever the owner is doing (with two pictures in flight the next claim can come
    // before the previous conversion's GPU work completes). Never blocks. A slot whose value could
    // not be signalled stays `reading` until its generation ends, never released early.
    void retire_slot(int index, const retiring_t &entry) {
      if (entry.fence_value == 0) {
        return;
      }
      std::lock_guard lock(retire_lock_);
      retiring_[index] = entry;
      if (free_completed_locked()) {
        arm_retire_locked();
      }
    }

    // The owner's check of the same, for a slot whose completion the thread pool could not wait
    // for. Never blocks. False once the device was removed.
    bool retire_slots() {
      if (!shared_) {
        return true;
      }
      bool device_present;
      {
        std::lock_guard lock(retire_lock_);
        device_present = free_completed_locked();
      }
      if (!device_present) {
        BOOST_LOG(warning) << "ReShade SBS receiver GPU read failed; this device must be recreated (device removed).";
        reset_resources();
        supported_ = false;
        return false;
      }
      return true;
    }

    // Caller holds retire_lock_. Frees every retiring slot whose reads completed, after the
    // generation, nonce and sequence checks. False if the device was removed: nothing is freed.
    bool free_completed_locked() {
      // An active entry implies the mapping: cancel_retirement() clears them before it is unmapped.
      if (std::none_of(retiring_.begin(), retiring_.end(), [](const retiring_t &retiring) {
            return retiring.active;
          }) ||
          !shared_) {
        return true;
      }
      const auto completed = retire_fence_->GetCompletedValue();
      if (completed == UINT64_MAX) {
        return false;
      }
      for (std::uint32_t i = 0; i < wire::slot_count; ++i) {
        auto &retiring = retiring_[i];
        if (!retiring.active || retiring.fence_value > completed) {
          continue;
        }
        wire::metadata_t current;
        auto &slot = shared_->slots[i];
        if (snapshot(*shared_, current) && current.generation == retiring.generation && current.accepted_consumer_nonce == retiring.nonce && read64(slot.sequence) == retiring.sequence) {
          claim(slot, retiring.generation, wire::slot_state::reading, wire::slot_state::free);
        }
        retiring = {};
      }
      return true;
    }

    // Caller holds retire_lock_. Waits on the thread pool for the lowest value still retiring; when
    // that fails the owner's retire_slots() frees the slot instead.
    void arm_retire_locked() {
      std::uint64_t lowest = 0;
      for (const auto &retiring : retiring_) {
        if (retiring.active && (lowest == 0 || retiring.fence_value < lowest)) {
          lowest = retiring.fence_value;
        }
      }
      if (!retire_wait_ || lowest == 0 || FAILED(retire_fence_->SetEventOnCompletion(lowest, retire_event_.get()))) {
        return;
      }
      SetThreadpoolWait(retire_wait_, retire_event_.get(), nullptr);
    }

    // Abandons every retiring slot: once this returns, no read-completion callback runs or starts
    // until another slot retires.
    void cancel_retirement() {
      {
        std::lock_guard lock(retire_lock_);
        retiring_ = {};
      }
      if (retire_wait_) {
        // A callback running now finds nothing to free and does not re-arm; one it re-armed
        // before the entries were cleared is cancelled here.
        SetThreadpoolWait(retire_wait_, nullptr, nullptr);
        WaitForThreadpoolWaitCallbacks(retire_wait_, TRUE);
      }
    }

    static void CALLBACK on_reads_completed(PTP_CALLBACK_INSTANCE, PVOID context, PTP_WAIT, TP_WAIT_RESULT) {
      auto *self = static_cast<impl_t *>(context);
      std::lock_guard lock(self->retire_lock_);
      // A removed device completes every value: leave it to the owner's retire_slots().
      if (self->free_completed_locked()) {
        self->arm_retire_locked();
      }
    }

    // Arms the wake on the held generation's fence once. Each completion re-arms it for the next
    // value on the thread pool, so every producer frame wakes the owner exactly once.
    void arm_wake() {
      if (!wait_ || !wake_ || !ready_fence_ || (wake_generation_ == metadata_.generation && wake_armed_.load(std::memory_order_acquire))) {
        return;
      }
      std::lock_guard lock(wake_lock_);
      // Releasing a replaced fence may signal registrations it still held; start clean.
      ResetEvent(wake_event_.get());
      wake_fence_ = ready_fence_;
      woken_completed_.store(0, std::memory_order_relaxed);
      wake_history_ = {};
      if (!rearm_locked()) {
        wake_fence_.Reset();
        wake_armed_.store(false, std::memory_order_release);
        wake_generation_ = 0;
        return;
      }
      wake_armed_.store(true, std::memory_order_release);
      wake_generation_ = metadata_.generation;
    }

    // Caller holds wake_lock_. A removed device completes every value: stop instead of spinning.
    bool rearm_locked() {
      const auto completed = wake_fence_->GetCompletedValue();
      if (completed == UINT64_MAX || FAILED(wake_fence_->SetEventOnCompletion(completed + 1, wake_event_.get()))) {
        return false;
      }
      SetThreadpoolWait(wait_, wake_event_.get(), nullptr);
      return true;
    }

    // Caller holds wake_lock_. Remembers when each newly completed fence value was first woken for.
    void record_wake_locked(std::uint64_t completed) {
      auto &latest = wake_history_[(wake_history_next_ + wake_history_.size() - 1) % wake_history_.size()];
      if (completed == UINT64_MAX || completed <= latest.completed) {
        return;
      }
      wake_history_[wake_history_next_] = {completed, std::chrono::steady_clock::now()};
      wake_history_next_ = (wake_history_next_ + 1) % wake_history_.size();
    }

    // Diagnostics: the delay from the first wake that reported `sequence` complete to its claim.
    void record_claim_after_wake(std::uint64_t sequence) {
      std::optional<std::chrono::steady_clock::time_point> woken_at;
      {
        std::lock_guard lock(wake_lock_);
        for (const auto &wake : wake_history_) {
          if (wake.completed >= sequence && (!woken_at || wake.at < *woken_at)) {
            woken_at = wake.at;
          }
        }
      }
      if (!woken_at) {
        return;
      }
      const auto delay = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - *woken_at);
      ++claims_after_wake_;
      wake_to_claim_total_ += delay;
      wake_to_claim_max_ = std::max(wake_to_claim_max_, delay);
    }

    void disarm_wake() {
      wake_generation_ = 0;
      if (!wait_) {
        return;
      }
      std::lock_guard lock(wake_lock_);
      wake_armed_.store(false, std::memory_order_release);
      wake_fence_.Reset();
      SetThreadpoolWait(wait_, nullptr, nullptr);
    }

    static void CALLBACK on_fence_advanced(PTP_CALLBACK_INSTANCE, PVOID context, PTP_WAIT, TP_WAIT_RESULT) {
      auto *self = static_cast<impl_t *>(context);
      {
        std::lock_guard lock(self->wake_lock_);
        if (self->wake_fence_) {
          const auto completed = self->wake_fence_->GetCompletedValue();
          self->woken_completed_.store(completed, std::memory_order_relaxed);
          self->wakes_.fetch_add(1, std::memory_order_relaxed);
          if (self->wake_timing_.load(std::memory_order_relaxed)) {
            self->record_wake_locked(completed);
          }
        }
        if (self->wake_fence_ && !self->rearm_locked()) {
          // The owner falls back to polling at stream cadence and re-arms on its next frame.
          self->wake_fence_.Reset();
          self->wake_armed_.store(false, std::memory_order_release);
        }
      }
      // A completion left over from a replaced fence only causes one spurious wake.
      if (self->wake_) {
        self->wake_();
      }
    }

    void reset_resources() {
      disarm_wake();
      cached_.reset();
      // Held and retiring reads are abandoned, never unlocked prematurely. A new generation has
      // new resources; the D3D runtime retains submitted resource references through completion.
      held_slot_ = -1;
      held_sequence_ = 0;
      held_reads_ended_ = false;
      held_reads_value_ = 0;
      cancel_retirement();
      for (auto &view : views_) {
        view.Reset();
      }
      for (auto &texture : textures_) {
        texture.Reset();
      }
      ready_fence_.Reset();
      metadata_ = {};
    }

    // Withdraws this receiver's request but keeps the mapping: its ring resources go, and its nonce
    // is cleared only while still current (a replacement converter's stays). The next poll that
    // fits writes a fresh nonce.
    void withdraw() {
      reset_resources();
      if (shared_ && nonce_) {
        InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&shared_->consumer_nonce), 0, static_cast<LONG64>(nonce_));
      }
      nonce_ = 0;
    }

    void detach() {
      reset_resources();
      if (shared_) {
        // Withdraw this connection so the producer does not build a generation
        // for a receiver that is gone (for example after a focus change). A
        // replacement receiver's nonce is left untouched.
        if (nonce_) {
          InterlockedCompareExchange64(reinterpret_cast<volatile LONG64 *>(&shared_->consumer_nonce), 0, static_cast<LONG64>(nonce_));
        }
        UnmapViewOfFile(shared_);
        shared_ = nullptr;
      }
      mapping_.reset();
      process_.reset();
      pid_ = 0;
      window_ = nonce_ = process_creation_ = 0;
      next_attach_ = {};
      next_request_ = {};
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11Device5> device5_;
    ComPtr<ID3D11DeviceContext> context_;
    observer_t observe_;
    window_query_t query_window_;
    // The source rectangle of the last connect(), which a child swapchain window must cover.
    ::reshade_bridge::window_owner::rect_t source_ {};

    // The last child swapchain window verdict (report_child).
    struct {
      std::uint64_t window = 0;
      ::reshade_bridge::window_owner::verdict verdict = ::reshade_bridge::window_owner::verdict::not_child;
      unsigned changes = 0;
      bool pending = false;
      std::chrono::steady_clock::time_point next_log {};
    } child_report_;

    bool supported_ = false;
    std::uint64_t adapter_luid_ = 0;
    DWORD pid_ = 0;
    std::uint64_t window_ = 0, process_creation_ = 0, nonce_ = 0;
    // Advertised with each new nonce; see set_stream_pq().
    std::uint32_t capabilities_ = wire::consumer_accepts_pq;
    // Written with each new nonce and whenever it changes; see set_depth(). Zero asks for nothing.
    std::uint32_t strength_milli_ = 0;
    std::uint32_t volume_word_ = 0;
    handle_t process_, mapping_;
    wire::shared_state_t *shared_ = nullptr;
    wire::metadata_t metadata_;
    std::array<ComPtr<ID3D11Texture2D>, wire::slot_count> textures_;
    std::array<ComPtr<ID3D11ShaderResourceView>, wire::slot_count> views_;
    ComPtr<ID3D11Fence> ready_fence_;
    std::optional<frame_t> cached_;
    // The slot behind cached_ (or the last frame before cached_ was dropped), still `reading`.
    int held_slot_ = -1;
    std::uint64_t held_sequence_ = 0;
    // The read fence was signalled (held_reads_value_) after every read since poll() last returned
    // the held frame.
    bool held_reads_ended_ = false;
    std::uint64_t held_reads_value_ = 0;
    // Read retirement: this context signals retire_fence_ (owner thread, retire_value_) after a
    // conversion's reads, and a replaced slot returns to free once its value completes, from the
    // owner or from the thread-pool wait on retire_event_. retire_lock_ guards retiring_ between them.
    ComPtr<ID3D11DeviceContext4> context4_;
    ComPtr<ID3D11Fence> retire_fence_;
    std::uint64_t retire_value_ = 0;
    handle_t retire_event_;
    PTP_WAIT retire_wait_ = nullptr;
    std::mutex retire_lock_;
    std::array<retiring_t, wire::slot_count> retiring_ {};
    std::chrono::steady_clock::time_point next_attach_ {};
    // The last producer refused for another export protocol (attach), named once.
    DWORD refused_pid_ = 0;
    std::uint64_t refused_creation_ = 0;
    // The last producer named for rendering on another adapter (poll_frame).
    DWORD mismatched_pid_ = 0;
    std::uint64_t mismatched_creation_ = 0;
    // Earliest next request after a ring that could not be opened (poll_frame).
    std::chrono::steady_clock::time_point next_request_ {};
    std::uint64_t reported_generation_ = 0;
    int reported_width_ = 0, reported_height_ = 0;
    // Metadata sequence of the last poll that read the metadata; a change means it was replaced.
    std::uint32_t observed_metadata_sequence_ = 0;
    // Owner-thread state of the fence wake. The thread-pool callback shares only wake_fence_.
    std::function<void()> wake_;
    handle_t wake_event_;
    PTP_WAIT wait_ = nullptr;
    std::uint64_t wake_generation_ = 0;
    std::atomic<bool> wake_armed_ {false};
    std::mutex wake_lock_;
    ComPtr<ID3D11Fence> wake_fence_;
    // Diagnostics (take_wake_counts): the fence value the latest wake saw, wakes and claims.
    std::atomic<std::uint64_t> woken_completed_ {0}, wakes_ {0};
    std::uint64_t claims_ = 0, claims_before_wake_ = 0, claims_after_wake_ = 0;
    std::chrono::nanoseconds wake_to_claim_total_ {}, wake_to_claim_max_ {};
    // Wake-to-claim timing, set once take_wake_counts() is first called.
    std::atomic<bool> wake_timing_ {false};

    // The latest newly completed fence values and when a wake first reported each (wake_lock_).
    struct wake_record_t {
      std::uint64_t completed = 0;
      std::chrono::steady_clock::time_point at {};
    };

    std::array<wake_record_t, 4> wake_history_ {};
    std::size_t wake_history_next_ = 0;
  };

  receiver_t::receiver_t(ID3D11Device *device, ID3D11DeviceContext *context, observer_t observe, window_query_t query_window):
      impl_(std::make_unique<impl_t>(device, context, std::move(observe), std::move(query_window))) {}

  receiver_t::~receiver_t() = default;

  std::optional<frame_t> receiver_t::poll(RECT source_rect, int output_width, int output_height) {
    return impl_->poll(source_rect, output_width, output_height);
  }

  std::optional<source_status_t> receiver_t::status(RECT source_rect, int output_width, int output_height) {
    return impl_->status(source_rect, output_width, output_height);
  }

  void receiver_t::set_depth(const stereo_depth::setting_t setting) {
    impl_->set_depth(setting);
  }

  void receiver_t::set_stream_pq(bool stream_pq) {
    impl_->set_stream_pq(stream_pq);
  }

  void receiver_t::set_frame_wake(std::function<void()> wake) {
    impl_->set_frame_wake(std::move(wake));
  }

  bool receiver_t::frame_wake_active() const {
    return impl_->frame_wake_active();
  }

  bool receiver_t::frame_held() const {
    return impl_->frame_held();
  }

  bool receiver_t::frame_pending() const {
    return impl_->frame_pending();
  }

  void receiver_t::retire() {
    impl_->retire();
  }

  void receiver_t::reads_recorded() {
    impl_->reads_recorded();
  }

  receiver_t::wake_counts_t receiver_t::take_wake_counts() {
    return impl_->take_wake_counts();
  }
}  // namespace platf::reshade_bridge
