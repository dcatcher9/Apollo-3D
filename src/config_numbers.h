/**
 * @file src/config_numbers.h
 * @brief Typed numeric options and virtual-key mappings from the host configuration.
 */
#pragma once

#include <charconv>
#include <chrono>
#include <cmath>
#include <optional>
#include <string_view>
#include <type_traits>
#include <unordered_map>

namespace config::detail {
  inline std::string_view trim_option(std::string_view text) {
    constexpr std::string_view space = " \t\r\n";
    const auto first = text.find_first_not_of(space);
    if (first == text.npos) {
      return {};
    }
    return text.substr(first, text.find_last_not_of(space) - first + 1);
  }

  template<class T>
  std::optional<T> parse_number(std::string_view text) {
    static_assert(std::is_same_v<T, int> || std::is_same_v<T, double>);
    text = trim_option(text);
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
      text = trim_option(text.substr(1, text.size() - 2));
    }
    if (text.starts_with('+')) {
      text.remove_prefix(1);
      if (text.starts_with('-')) {
        return std::nullopt;
      }
    }
    if (text.empty()) {
      return std::nullopt;
    }

    T result {};
    const auto end = text.data() + text.size();
    std::from_chars_result read;
    if constexpr (std::is_same_v<T, int>) {
      const bool hex = text.starts_with("0x") || text.starts_with("0X");
      if (hex) {
        text.remove_prefix(2);
        if (text.starts_with('-')) {
          return std::nullopt;
        }
      }
      read = std::from_chars(text.data(), end, result, hex ? 16 : 10);
    } else {
      read = std::from_chars(text.data(), end, result);
      if (!std::isfinite(result)) {
        return std::nullopt;
      }
    }
    if (read.ec != std::errc {} || read.ptr != end) {
      return std::nullopt;
    }
    return result;
  }

  // Validate all pairs before changing defaults. The last explicit mapping wins.
  inline bool apply_keybindings(std::string_view text, std::unordered_map<int, int> &bindings) {
    text = trim_option(text);
    if (text.starts_with('[') && text.ends_with(']')) {
      text = trim_option(text.substr(1, text.size() - 2));
    }
    std::unordered_map<int, int> overrides;
    std::optional<int> source;
    while (!text.empty()) {
      const auto comma = text.find(',');
      const auto code = parse_number<int>(text.substr(0, comma));
      if (!code || *code < 0 || *code > 0xff) {
        return false;
      }
      if (source) {
        overrides.insert_or_assign(*source, *code);
        source.reset();
      } else {
        source = code;
      }
      if (comma == text.npos) {
        break;
      }
      text = trim_option(text.substr(comma + 1));
    }
    if (source) {
      return false;
    }
    for (const auto &[key, value] : overrides) {
      bindings.insert_or_assign(key, value);
    }
    return true;
  }

  inline std::optional<std::chrono::duration<double>> repeat_period(double frequency) {
    using clock = std::chrono::steady_clock;
    using seconds = std::chrono::duration<double>;
    if (!(frequency > 0)) {
      return std::nullopt;
    }
    const seconds period {1.0 / frequency};
    // TaskPool converts floating delays to nanoseconds and adds them to now.
    if (period < std::chrono::nanoseconds {1} || period >= clock::time_point::max() - clock::now()) {
      return std::nullopt;
    }
    return period;
  }
}  // namespace config::detail
