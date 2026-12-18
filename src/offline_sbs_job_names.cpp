/**
 * @file src/offline_sbs_job_names.cpp
 * @brief Spellings of a job's state and the checks on what a conversion request names.
 */

#include "offline_sbs_job_names.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cwctype>
#include <regex>

#include "offline_sbs_job_files.h"
#include "offline_sbs_job_worker.h"

using namespace std::literals;

namespace offline_sbs {
  namespace fs = std::filesystem;
  using namespace job_detail;

  namespace job_detail {
    const char *to_string(output_location_e value) {
      switch (value) {
        case output_location_e::input_directory:
          return "input-directory";
      }
      return "unknown";
    }

    const char *to_string(job_state_e value) {
      switch (value) {
        case job_state_e::queued:
          return "queued";
        case job_state_e::running:
          return "running";
        case job_state_e::publishing:
          return "publishing";
        case job_state_e::canceling:
          return "canceling";
        case job_state_e::canceled:
          return "canceled";
        case job_state_e::complete:
          return "complete";
        case job_state_e::failed:
          return "failed";
        case job_state_e::interrupted:
          return "interrupted";
      }
      return "unknown";
    }

    const char *to_string(error_code_e value) {
      switch (value) {
        case error_code_e::none:
          return "none";
        case error_code_e::not_initialized:
          return "not_initialized";
        case error_code_e::invalid_request:
          return "invalid_request";
        case error_code_e::busy:
          return "busy";
        case error_code_e::not_found:
          return "not_found";
        case error_code_e::conflict:
          return "conflict";
        case error_code_e::unavailable:
          return "unavailable";
        case error_code_e::io_error:
          return "io_error";
      }
      return "unknown";
    }

    std::optional<operation_e> parse_operation(const std::string_view value) {
      if (value == "evaluate") {
        return operation_e::evaluate;
      }
      if (value == "convert") {
        return operation_e::convert;
      }
      return std::nullopt;
    }

    std::optional<output_location_e> parse_output_location(
      const std::string_view value
    ) {
      if (value == "input-directory") {
        return output_location_e::input_directory;
      }
      return std::nullopt;
    }

    std::optional<job_state_e> parse_job_state(const std::string_view value) {
      constexpr std::array values {
        job_state_e::queued,
        job_state_e::running,
        job_state_e::publishing,
        job_state_e::canceling,
        job_state_e::canceled,
        job_state_e::complete,
        job_state_e::failed,
        job_state_e::interrupted,
      };
      for (const auto candidate : values) {
        if (value == to_string(candidate)) {
          return candidate;
        }
      }
      return std::nullopt;
    }

    bool is_terminal(const job_state_e state) {
      return state == job_state_e::canceled ||
             state == job_state_e::complete ||
             state == job_state_e::failed ||
             state == job_state_e::interrupted;
    }

    std::int64_t unix_time_ms() {
      return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch()
      ).count();
    }

    bool valid_job_id(const std::string_view id) {
      static const std::regex expression {
        R"(^[0-9A-F]{8}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{12}$)"
      };
      return std::regex_match(id.begin(), id.end(), expression);
    }
  }  // namespace job_detail

  namespace {
    bool is_managed_staging_filename(const fs::path &filename) {
      auto name = path_to_utf8(filename.filename());
      auto folded = name;
      std::ranges::transform(folded, folded.begin(), [](const unsigned char c) {
        return static_cast<char>(std::tolower(c));
      });
      constexpr auto marker = ".sunshine3d-"sv;
      const auto marker_at = folded.rfind(marker);
      if (marker_at == std::string::npos || marker_at == 0) {
        return false;
      }
      const auto id_at = marker_at + marker.size();
      constexpr std::size_t job_id_size = 36;
      if (id_at + job_id_size > name.size()) {
        return false;
      }
      auto job_id = name.substr(id_at, job_id_size);
      std::ranges::transform(job_id, job_id.begin(), [](const unsigned char c) {
        return static_cast<char>(std::toupper(c));
      });
      if (!valid_job_id(job_id)) {
        return false;
      }
      const auto suffix = folded.substr(id_at + job_id_size);
      return suffix == ".part.mkv" || suffix == ".part.mp4";
    }

    bool same_path_component(
      const fs::path &left,
      const fs::path &right
    ) {
      auto left_native = left.native();
      auto right_native = right.native();
      std::ranges::transform(left_native, left_native.begin(), [](const wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
      });
      std::ranges::transform(right_native, right_native.begin(), [](const wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
      });
      return left_native == right_native;
    }

    bool path_is_same_or_ancestor(
      const fs::path &candidate,
      const fs::path &path
    ) {
      auto candidate_part = candidate.begin();
      auto path_part = path.begin();
      for (
        ;
        candidate_part != candidate.end() && path_part != path.end();
        ++candidate_part, ++path_part
      ) {
        if (!same_path_component(*candidate_part, *path_part)) {
          return false;
        }
      }
      return candidate_part == candidate.end();
    }
  }  // namespace

  namespace job_detail {
    bool managed_roots_overlap(
      const fs::path &left,
      const fs::path &right
    ) {
      return path_is_same_or_ancestor(left, right) ||
             path_is_same_or_ancestor(right, left);
    }

    bool valid_output_name(const std::string &name) {
      if (
        name.empty() || name.size() > 180 ||
        name.back() == ' ' || name.back() == '.'
      ) {
        return false;
      }
      const fs::path path = path_from_utf8(name);
      if (
        path.has_parent_path() || path.filename() != path ||
        name == "." || name == ".." ||
        is_managed_staging_filename(path)
      ) {
        return false;
      }
      if (std::any_of(name.begin(), name.end(), [](const unsigned char c) {
            return c < 0x20 || c == '<' || c == '>' || c == ':' ||
                   c == '"' || c == '/' || c == '\\' || c == '|' ||
                   c == '?' || c == '*';
          })) {
        return false;
      }

      // Win32 device names reserve the component before the first dot, regardless of later
      // extensions (for example, CON.preview.mkv is still the CON device).
      auto device_component = name.substr(0, name.find('.'));
      std::transform(
        device_component.begin(),
        device_component.end(),
        device_component.begin(),
        [](const unsigned char c) {
        return static_cast<char>(std::toupper(c));
      });
      static const std::array reserved {
        "CON"sv, "PRN"sv, "AUX"sv, "NUL"sv, "CLOCK$"sv,
        "CONIN$"sv, "CONOUT$"sv,
        "COM1"sv, "COM2"sv, "COM3"sv, "COM4"sv, "COM5"sv,
        "COM6"sv, "COM7"sv, "COM8"sv, "COM9"sv,
        "LPT1"sv, "LPT2"sv, "LPT3"sv, "LPT4"sv, "LPT5"sv,
        "LPT6"sv, "LPT7"sv, "LPT8"sv, "LPT9"sv,
      };
      if (
        std::find(
          reserved.begin(),
          reserved.end(),
          device_component
        ) != reserved.end()
      ) {
        return false;
      }
      auto extension = path.extension().string();
      std::transform(
        extension.begin(),
        extension.end(),
        extension.begin(),
        [](const unsigned char c) {
          return static_cast<char>(std::tolower(c));
        }
      );
      return extension == ".mkv" || extension == ".mp4";
    }

    bool valid_codec(const std::string_view codec) {
      return codec == "hevc_nvenc" ||
             codec == "av1_nvenc";
    }
  }  // namespace job_detail
}  // namespace offline_sbs
