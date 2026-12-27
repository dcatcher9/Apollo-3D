// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "stereo_volume.h"

#include "reshade_bridge_protocol.h"

#ifdef _MSC_VER
  #include <intrin.h>
#endif

namespace reshade_bridge {
  // Both sides map the same aligned 16 bytes. Use a hardware CAS, since a
  // process-local lock cannot protect a request shared with another process.
  struct alignas(16) strength_request_t {
    std::uint64_t nonce;
    std::uint32_t milli;
    std::uint32_t reserved = 0;
    bool operator==(const strength_request_t &other) const {
      return nonce == other.nonce && milli == other.milli && reserved == other.reserved;
    }
  };
  static_assert(offsetof(shared_state_t, strength_nonce) % alignof(strength_request_t) == 0);
  static_assert(offsetof(shared_state_t, consumer_strength_milli) ==
                offsetof(shared_state_t, strength_nonce) + offsetof(strength_request_t, milli));
  static_assert(offsetof(shared_state_t, strength_nonce) + sizeof(strength_request_t) <= offsetof(shared_state_t, own_stereo));

  // The last word was zero on legacy writers. Tag the new payload so stale
  // padding or a replaced consumer cannot turn on relief.
  constexpr std::uint32_t volume_tag = 0x564f0000u;
  constexpr std::uint32_t encode_volume(int percent) {
    return stereo_volume::valid(percent) ? volume_tag | static_cast<std::uint32_t>(percent) : 0u;
  }

  constexpr unsigned answered_volume(std::uint64_t nonce, strength_request_t value) {
    return nonce && value.nonce == nonce && value.milli >= consumer_strength_minimum_milli &&
           value.milli <= consumer_strength_maximum_milli && value.reserved >= volume_tag &&
           value.reserved <= volume_tag + stereo_volume::maximum ? value.reserved - volume_tag : 0u;
  }

  // Return the pair observed at the exchange, whether or not the write succeeded.
#if defined(__GNUC__) && defined(__x86_64__) && !defined(_MSC_VER)
  __attribute__((target("cx16")))
#endif
  inline strength_request_t compare_exchange_strength(shared_state_t &shared, strength_request_t expected, strength_request_t desired) {
#ifdef _MSC_VER
    const auto high = [](strength_request_t value) {
      return static_cast<__int64>((std::uint64_t {value.reserved} << 32) | value.milli);
    };
    alignas(16) __int64 prior[2] {static_cast<__int64>(expected.nonce), high(expected)};
    _InterlockedCompareExchange128(reinterpret_cast<__int64 *>(&shared.strength_nonce),
      high(desired), static_cast<__int64>(desired.nonce), prior);
    return {static_cast<std::uint64_t>(prior[0]), static_cast<std::uint32_t>(prior[1]),
            static_cast<std::uint32_t>(static_cast<std::uint64_t>(prior[1]) >> 32)};
#else
    using word_t = unsigned __int128;
    const auto prior = __sync_val_compare_and_swap(reinterpret_cast<word_t *>(&shared.strength_nonce),
      __builtin_bit_cast(word_t, expected), __builtin_bit_cast(word_t, desired));
    return __builtin_bit_cast(strength_request_t, prior);
#endif
  }

  inline strength_request_t read_strength(shared_state_t &shared) {
    return compare_exchange_strength(shared, {}, {});
  }

  inline void declare_strength(shared_state_t &shared, strength_request_t desired) {
    auto prior = read_strength(shared);
    for (;;) {
      const auto observed = compare_exchange_strength(shared, prior, desired);
      if (observed == prior) return;
      prior = observed;
    }
  }

  inline void update_strength(shared_state_t &shared, strength_request_t desired) {
    const auto prior = read_strength(shared);
    if (prior.nonce == desired.nonce && !(prior == desired)) {
      // Only one writer per nonce. On failure another receiver has taken over.
      compare_exchange_strength(shared, prior, desired);
    }
  }
}  // namespace reshade_bridge
