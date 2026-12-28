/**
 * @file src/platform/windows/ar_glasses_config_store.cpp
 * @brief Strict reads, one-line replacement and atomic writes of the configuration file.
 */
#include "ar_glasses_config_store.h"

#include "ar_glasses.h"
#include "misc.h"
#include "src/config.h"
#include "atomic_file.h"
#include "src/logging.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <windows.h>

namespace ar_glasses {
  using namespace std::literals;
  using namespace internal;

  namespace {
    /** The option that a line sets. A comment gives a name that no option has. */
    std::string_view option_of(std::string_view line) {
      const auto first = line.find_first_not_of(" \t");
      const auto equals = line.find('=');
      if (equals == std::string_view::npos || equals <= first) {
        return {};
      }
      return line.substr(first, line.find_last_not_of(" \t", equals - 1) - first + 1);
    }
  }  // namespace

  namespace internal {
    std::mutex device_mutex;

    std::optional<std::string> read_config_file_strict() {
      const std::filesystem::path path = platf::from_utf8(config::sunshine.config_file);
      std::ifstream input(path, std::ios::binary);
      if (!input) {
        return std::nullopt;
      }
      std::string contents {
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>(),
      };
      if (input.bad()) {
        return std::nullopt;
      }
      return contents;
    }

    std::optional<std::string> read_config_lines(const std::function<bool(std::string_view option)> &wanted) {
      const auto contents = read_config_file_strict();
      if (!contents) {
        std::error_code error;
        const bool exists = std::filesystem::exists(platf::from_utf8(config::sunshine.config_file), error);
        return exists || error ? std::nullopt : std::optional {std::string {}};
      }
      std::string lines;
      for (std::size_t cursor = 0; cursor < contents->size();) {
        const auto line_end = std::min(contents->find('\n', cursor), contents->size());
        auto line = std::string_view {*contents}.substr(cursor, line_end - cursor);
        if (line.ends_with('\r')) {
          line.remove_suffix(1);
        }
        if (wanted(option_of(line))) {
          lines.append(line).append("\n");
        }
        cursor = line_end + 1;
      }
      return lines;
    }

    std::string replace_config_value(std::string contents, std::string_view key, std::string_view value) {
      const std::string replacement = std::string(key) + " = " + std::string(value);
      size_t cursor = 0;
      while (cursor < contents.size()) {
        const auto newline = contents.find('\n', cursor);
        const auto line_end = newline == std::string::npos ? contents.size() : newline;
        std::string_view line(contents.data() + cursor, line_end - cursor);
        const bool had_carriage_return = !line.empty() && line.back() == '\r';
        if (!line.empty() && line.back() == '\r') {
          line.remove_suffix(1);
        }
        if (option_of(line) == key) {
          contents.replace(cursor, line_end - cursor, replacement + (had_carriage_return ? "\r" : ""));
          return contents;
        }
        if (newline == std::string::npos) {
          break;
        }
        cursor = newline + 1;
      }

      const std::string_view newline = contents.find("\r\n") != std::string::npos ? "\r\n" : "\n";
      if (!contents.empty() && contents.back() != '\n') {
        contents.append(newline);
      }
      contents.append(replacement).append(newline);
      return contents;
    }

    std::string replace_managed_config_value(std::string contents, std::string_view value) {
      return replace_config_value(std::move(contents), managed_config_key, value);
    }

    bool write_config_atomically(std::string_view contents) {
      const std::filesystem::path path = platf::from_utf8(config::sunshine.config_file);
      return file_handler::replace_contents(path, contents);
    }
  }  // namespace internal

  std::optional<std::string> read_config() {
    std::lock_guard lock(device_mutex);
    return read_config_lines([](std::string_view) {
      return true;
    });
  }

  bool persist_config_value(std::string_view key, std::string_view value) {
    // device_mutex is the single writer lock for the configuration file.
    std::lock_guard lock(device_mutex);
    auto contents = read_config_file_strict();
    if (!contents) {
      BOOST_LOG(error) << "Could not read the complete configuration file; refusing to replace it while saving ["sv
                       << key << "]."sv;
      return false;
    }
    if (!write_config_atomically(replace_config_value(std::move(*contents), key, value))) {
      BOOST_LOG(error) << "Could not save ["sv << key << "] to "sv << config::sunshine.config_file << '.';
      return false;
    }
    return true;
  }
}  // namespace ar_glasses
