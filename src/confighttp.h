/**
 * @file src/confighttp.h
 * @brief Declarations for the Web UI Config HTTP server.
 */
#pragma once

// standard includes
#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

// lib includes
#include <nlohmann/json_fwd.hpp>

#define WEB_DIR SUNSHINE_ASSETS_DIR "/web/"

using namespace std::chrono_literals;

namespace confighttp {
  constexpr auto PORT_HTTPS = 1;
  constexpr auto SESSION_EXPIRE_DURATION = 24h * 15;

  constexpr std::size_t OFFLINE_SBS_REQUEST_MAX_BYTES = 64ull * 1024ull;
  // Preserve existing app/config and cover-upload payloads while placing a finite transport
  // ceiling on the Web UI. A header-time route selector applies the stricter offline limit before
  // declared-body transfer or cumulative chunk acceptance.
  constexpr std::size_t WEB_UI_REQUEST_STREAM_MAX_BYTES =
    32ull * 1024ull * 1024ull;

  enum class bounded_content_length_e {
    absent_or_within_limit,
    invalid,
    exceeds_limit,
  };

  [[nodiscard]] bounded_content_length_e validate_bounded_content_length(
    std::optional<std::string_view> value,
    std::size_t maximum
  );

  [[nodiscard]] std::size_t request_content_length_limit(
    std::string_view method,
    std::string_view path
  );

  /** Whether an option is not the settings form's to change: the depth of a screen has its own
   *  route, and what means nothing to this version may belong to another one that shares the file.
   *  A save of the form keeps the file's own lines for these. */
  [[nodiscard]] bool keeps_saved_line(std::string_view option);
  /** Take these options out of what a form sends. It may have been open since before a change. */
  void erase_kept_options(nlohmann::json &config);

  // Consume the current app array, retaining unknown entries and first-match UUID ordering.
  nlohmann::json reorder_app_list(nlohmann::json apps, const nlohmann::json &order_uuids);

  // Parser diagnostics can retain malformed input bytes; always serialize them as valid JSON.
  std::string make_bad_request_body(std::string_view error_message);

  std::string make_auth_cookie(std::string_view token);
  void start();
}  // namespace confighttp
