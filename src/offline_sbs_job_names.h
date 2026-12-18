/**
 * @file src/offline_sbs_job_names.h
 * @brief Job-manager-private spellings of a job's state and the checks on what a request names.
 *
 * The state, error and output-location spellings of the job record and its replies, and the
 * job-id, output-name, codec and managed-root checks the manager applies before it admits a job.
 */
#pragma once

#include "offline_sbs_job.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace offline_sbs::job_detail {
  const char *to_string(output_location_e value);
  const char *to_string(job_state_e value);
  const char *to_string(error_code_e value);

  std::optional<operation_e> parse_operation(std::string_view value);
  std::optional<output_location_e> parse_output_location(std::string_view value);
  std::optional<job_state_e> parse_job_state(std::string_view value);

  bool is_terminal(job_state_e state);
  std::int64_t unix_time_ms();

  bool valid_job_id(std::string_view id);
  // Whether either managed root is the other or lies inside it, compared without case.
  bool managed_roots_overlap(
    const std::filesystem::path &left,
    const std::filesystem::path &right
  );
  bool valid_output_name(const std::string &name);
  bool valid_codec(std::string_view codec);
}  // namespace offline_sbs::job_detail
