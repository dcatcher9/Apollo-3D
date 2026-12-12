/**
 * @file src/config.cpp
 * @brief Definitions for the configuration of Sunshine.
 */
// standard includes
#include <algorithm>
#include <charconv>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <thread>
#include <unordered_map>
#include <utility>

// lib includes
#include <boost/asio.hpp>
#include <boost/filesystem.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

// local includes
#include "config.h"
#include "entry_handler.h"
#include "file_handler.h"
#include "logging.h"
#include "network.h"
#include "nvhttp.h"
#include "platform/common.h"
#include "platform/windows/open3d_emitter.h"
#include "rtsp.h"
#include "stream.h"
#include "utility.h"
#include "video.h"

#include "platform/windows/utils.h"

#include <shellapi.h>

namespace fs = std::filesystem;
using namespace std::literals;

#define CA_DIR "credentials"
#define PRIVATE_KEY_FILE CA_DIR "/cakey.pem"
#define CERTIFICATE_FILE CA_DIR "/cacert.pem"

#define APPS_JSON_PATH platf::appdata().string() + "/apps.json"

#include "platform/windows/host3d_subtitle_apps.h"

namespace config {

  namespace nv {

    nvenc::nvenc_two_pass twopass_from_view(const ::std::string_view &preset) {
      if (preset == "disabled") {
        return nvenc::nvenc_two_pass::disabled;
      }
      if (preset == "quarter_res") {
        return nvenc::nvenc_two_pass::quarter_resolution;
      }
      if (preset == "full_res") {
        return nvenc::nvenc_two_pass::full_resolution;
      }
      BOOST_LOG(warning) << "config: unknown nvenc_twopass value: " << preset;
      return nvenc::nvenc_two_pass::quarter_resolution;
    }

  }  // namespace nv

  video_t video {
    {},  // nv
    true,  // nv_realtime_hags
    true,  // nv_opengl_vulkan_on_dxgi
    true,  // nv_sunshine_high_power_mode
    {},  // adapter_name
    {},  // output_name
    default_local_ar_virtual_display_only,  // local_ar_virtual_display_only
    "host",  // local_ar_mode
    {},  // local_monitor
    video_t::local_surface_e::ar_glasses,  // local_surface

    0,  // max_bitrate
    0,  // minimum_fps_target (0 = max(requested framerate / 5, 10 FPS); never above the requested framerate)

    {},  // sbs (tuned defaults are the sbs_t member initializers in config.h)
  };

  audio_t audio {
    {},  // audio_sink
    {},  // virtual_sink
  };

  stream_t stream {
    10s,  // ping_timeout
    60s,  // session_resume_grace

    APPS_JSON_PATH,

    20,  // fecPercentage

    0,  // packet_size_limit
  };

  nvhttp_t nvhttp {
    "lan",  // origin web manager

    PRIVATE_KEY_FILE,
    CERTIFICATE_FILE,

    platf::get_host_name(),  // sunshine_name,
    "sunshine_state.json"s,  // file_state
  };

  input_t input {
    {
      {0x10, 0xA0},
      {0x11, 0xA2},
      {0x12, 0xA4},
    },
    -1ms,  // back_button_timeout
    500ms,  // key_repeat_delay
    std::chrono::duration<double> {1 / 24.9},  // key_repeat_period

    {
      platf::supported_gamepads(nullptr).front().name.data(),
      platf::supported_gamepads(nullptr).front().name.size(),
    },  // Default gamepad
    true,  // back as touchpad click enabled (manual DS4 only)
    true,  // client gamepads with motion events are emulated as DS4
    true,  // client gamepads with touchpads are emulated as DS4

    true,  // always send scancodes
    true,  // high resolution scrolling
    true,  // native pen/touch support
    true,  // forward_rumble
  };

  sunshine_t sunshine {
    false,  // hide_tray_controls
    true,  // enable_pairing
    true,  // enable_discovery
    default_virtual_display_restart_explorer,  // virtual_display_restart_explorer
    "en",  // locale
    2,  // min_log_level
    false,  // diagnostics_enabled
    0,  // flags
    {},  // User file
    {},  // Username
    {},  // Password
    {},  // Password Salt
    platf::appdata().string() + "/sunshine.conf",  // config file
    {},  // cmd args
    47989,  // Base port number
    "ipv4",  // Address family
    {},  // Bind address (empty = all interfaces)
    platf::appdata().string() + "/sunshine.log",  // log file
    true,  // system_tray
    {},  // prep commands
  };

  bool endline(char ch) {
    return ch == '\r' || ch == '\n';
  }

  bool space_tab(char ch) {
    return ch == ' ' || ch == '\t';
  }

  bool whitespace(char ch) {
    return space_tab(ch) || endline(ch);
  }

  bool is_retired_config_option(const std::string_view name) {
    // sbs_3d_foreground_subtitles was a host-wide switch; sbs_3d_subtitle_apps replaces it.
    return name == "sbs_3d_foreground_subtitles"sv;
  }

  template<class It>
  It find_inline_comment(It begin, It end) {
    bool quoted = false;
    bool escaped = false;
    for (auto pos = begin; pos != end; ++pos) {
      if (quoted && escaped) {
        escaped = false;
      } else if (quoted && *pos == '\\') {
        escaped = true;
      } else if (*pos == '"') {
        quoted = !quoted;
      } else if (!quoted && *pos == '#' && (pos == begin || whitespace(*(pos - 1)))) {
        return pos;
      }
    }
    return end;
  }

  std::string to_string(const char *begin, const char *end) {
    std::string result;
    auto pos = begin;
    while (pos != end) {
      const auto endl = std::find_if(pos, end, endline);
      result.append(pos, find_inline_comment(pos, endl));
      pos = endl;
      // Keep list elements separated even when an entire comment line was removed. Scalar
      // ranges already end before the inline comment; this pass must use the same hash policy.
      while (pos != end && endline(*pos)) {
        result.push_back(*pos++);
      }
    }

    return result;
  }

  // Returns the position after the ']' that closes a list entered just before `skipper`, or
  // `end` when it never closes. Brackets inside a double-quoted string (a command such as
  // "echo ]") are text, with the same quote and escape rules as find_inline_comment(); a
  // quote does not continue past its line.
  template<class It>
  It skip_list(It skipper, It end, bool *closed = nullptr) {
    int stack = 1;
    bool quoted = false;
    bool escaped = false;
    while (skipper != end && stack) {
      if (endline(*skipper)) {
        quoted = escaped = false;
      } else if (quoted && escaped) {
        escaped = false;
      } else if (quoted && *skipper == '\\') {
        escaped = true;
      } else if (*skipper == '"') {
        quoted = !quoted;
      } else if (!quoted && *skipper == '[') {
        ++stack;
      } else if (!quoted && *skipper == ']') {
        --stack;
      }

      ++skipper;
    }

    if (closed) {
      *closed = stack == 0;
    }
    return skipper;
  }

  std::pair<
    ::std::string_view::const_iterator,
    ::std::optional<std::pair<std::string, std::string>>>
    parse_option(::std::string_view::const_iterator begin, ::std::string_view::const_iterator end) {
    begin = std::find_if_not(begin, end, whitespace);
    auto endl = std::find_if(begin, end, endline);
    // Only an unquoted '#' at line start/after whitespace begins a comment. The value-copy
    // pass below shares this policy, including quoted JSON strings in multiline lists.
    auto endc = find_inline_comment(begin, endl);
    endc = std::find_if(std::make_reverse_iterator(endc), std::make_reverse_iterator(begin), std::not_fn(whitespace)).base();

    auto eq = std::find(begin, endc, '=');
    if (eq == endc || eq == begin) {
      return std::make_pair(endl, std::nullopt);
    }

    auto end_name = std::find_if_not(std::make_reverse_iterator(eq), std::make_reverse_iterator(begin), space_tab).base();
    auto begin_val = std::find_if_not(eq + 1, endc, space_tab);

    if (begin_val == endc) {
      // Empty value (or nothing but an inline comment after '=').
      return std::make_pair(endl, std::nullopt);
    }

    // The value ends at the inline comment (whitespace-trimmed); lists extend to their ']'.
    auto val_end = endc;

    // Lists might contain newlines
    if (*begin_val == '[') {
      bool closed = false;
      const auto list_end = skip_list(begin_val + 1, end, &closed);
      if (!closed) {
        // Without its ']' the list would take the rest of the file as its value. Drop this
        // option alone and continue with the next line.
        BOOST_LOG(warning) << "config: Missing ']' in config option: " << to_string(begin, end_name);
        return std::make_pair(endl, std::nullopt);
      }
      endl = list_end;
      val_end = endl;
    }

    return std::make_pair(
      endl,
      std::make_pair(to_string(begin, end_name), to_string(begin_val, val_end))
    );
  }

  std::unordered_map<std::string, std::string> parse_config(const ::std::string_view &file_content) {
    std::unordered_map<std::string, std::string> vars;

    auto pos = std::begin(file_content);
    auto end = std::end(file_content);

    while (pos < end) {
      // auto newline = std::find_if(pos, end, [](auto ch) { return ch == '\n' || ch == '\r'; });
      TUPLE_2D(endl, var, parse_option(pos, end));

      pos = endl;
      if (pos != end) {
        // A line break is "\r\n", "\n" or a lone "\r"; only the pair is two characters.
        pos += (*pos == '\r' && pos + 1 != end && *(pos + 1) == '\n') ? 2 : 1;
      }

      if (!var || is_retired_config_option(var->first)) {
        continue;
      }

      vars.emplace(std::move(*var));
    }

    return vars;
  }

  void string_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::string &input) {
    auto it = vars.find(name);
    if (it == std::end(vars)) {
      return;
    }

    input = std::move(it->second);

    vars.erase(it);
  }

  template<typename T, typename F>
  void generic_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, T &input, F &&f) {
    std::string tmp;
    string_f(vars, name, tmp);
    if (!tmp.empty()) {
      input = f(tmp);
    }
  }

  void string_restricted_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::string &input, const std::vector<::std::string_view> &allowed_vals) {
    std::string temp;
    string_f(vars, name, temp);

    for (auto &allowed_val : allowed_vals) {
      if (temp == allowed_val) {
        input = std::move(temp);
        return;
      }
    }
  }

  void path_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, fs::path &input) {
    // appdata needs to be retrieved once only
    static auto appdata = platf::appdata();

    std::string temp;
    string_f(vars, name, temp);

    if (!temp.empty()) {
      input = temp;
    }

    if (input.is_relative()) {
      input = appdata / input;
    }

    auto dir = input;
    dir.remove_filename();

    // Ensure the directories exists
    if (!fs::exists(dir)) {
      fs::create_directories(dir);
    }
  }

  void path_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::string &input) {
    fs::path temp = input;

    path_f(vars, name, temp);

    input = temp.string();
  }

  void int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, int &input) {
    auto it = vars.find(name);

    if (it == std::end(vars)) {
      return;
    }

    ::std::string_view val = it->second;

    // If value is something like: "756" instead of 756
    if (val.size() >= 2 && val[0] == '"') {
      val = val.substr(1, val.size() - 2);
    }

    // If that integer is in hexadecimal
    if (val.size() >= 2 && val.substr(0, 2) == "0x"sv) {
      input = util::from_hex<int>(val.substr(2));
    } else {
      input = util::from_view(val);
    }

    vars.erase(it);
  }

  void int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, ::std::optional<int> &input) {
    auto it = vars.find(name);

    if (it == std::end(vars)) {
      return;
    }

    ::std::string_view val = it->second;

    // If value is something like: "756" instead of 756
    if (val.size() >= 2 && val[0] == '"') {
      val = val.substr(1, val.size() - 2);
    }

    // If that integer is in hexadecimal
    if (val.size() >= 2 && val.substr(0, 2) == "0x"sv) {
      input = util::from_hex<int>(val.substr(2));
    } else {
      input = util::from_view(val);
    }

    vars.erase(it);
  }

  template<class F>
  void int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, int &input, F &&f) {
    std::string tmp;
    string_f(vars, name, tmp);
    if (!tmp.empty()) {
      input = f(tmp);
    }
  }

  template<class F>
  void int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, ::std::optional<int> &input, F &&f) {
    std::string tmp;
    string_f(vars, name, tmp);
    if (!tmp.empty()) {
      input = f(tmp);
    }
  }

  void int_between_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, int &input, const std::pair<int, int> &range) {
    int temp = input;

    int_f(vars, name, temp);

    TUPLE_2D_REF(lower, upper, range);
    if (temp >= lower && temp <= upper) {
      input = temp;
    }
  }

  std::optional<bool> parse_bool(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
      return static_cast<char>(std::tolower(ch));
    });
    constexpr auto space = " \t\r\n"sv;
    const auto first = value.find_first_not_of(space);
    if (first == std::string::npos) {
      return std::nullopt;
    }
    const auto token = std::string_view(value).substr(first, value.find_last_not_of(space) - first + 1);
    if (token == "true"sv || token == "yes"sv || token == "enable"sv || token == "enabled"sv || token == "on"sv || token == "1"sv) {
      return true;
    }
    if (token == "false"sv || token == "no"sv || token == "disable"sv || token == "disabled"sv || token == "off"sv || token == "0"sv) {
      return false;
    }
    return std::nullopt;
  }

  void bool_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, bool &input) {
    std::string tmp;
    string_f(vars, name, tmp);

    if (tmp.empty()) {
      return;
    }

    input = parse_bool(std::move(tmp)).value_or(false);
  }

  void double_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, double &input) {
    std::string tmp;
    string_f(vars, name, tmp);

    if (tmp.empty()) {
      return;
    }

    char *c_str_p;
    auto val = std::strtod(tmp.c_str(), &c_str_p);

    if (c_str_p == tmp.c_str()) {
      return;
    }

    input = val;
  }

  void double_between_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, double &input, const std::pair<double, double> &range) {
    double temp = input;

    double_f(vars, name, temp);

    TUPLE_2D_REF(lower, upper, range);
    if (temp >= lower && temp <= upper) {
      input = temp;
    }
  }

  void list_string_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::vector<std::string> &input) {
    std::string string;
    string_f(vars, name, string);

    if (string.empty()) {
      return;
    }

    input.clear();

    auto begin = std::cbegin(string);
    if (*begin == '[') {
      ++begin;
    }

    begin = std::find_if_not(begin, std::cend(string), whitespace);
    if (begin == std::cend(string)) {
      return;
    }

    auto pos = begin;
    while (pos < std::cend(string)) {
      if (*pos == '[') {
        const auto after = skip_list(pos + 1, std::cend(string));
        pos = after == std::cend(string) ? after : after + 1;
      } else if (*pos == ']') {
        break;
      } else if (*pos == ',') {
        input.emplace_back(begin, pos);
        pos = begin = std::find_if_not(pos + 1, std::cend(string), whitespace);
      } else {
        ++pos;
      }
    }

    if (pos != begin) {
      input.emplace_back(begin, pos);
    }
  }

  void list_prep_cmd_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::vector<prep_cmd_t> &input) {
    std::string string;
    string_f(vars, name, string);

    std::stringstream jsonStream;

    // check if string is empty, i.e. when the value doesn't exist in the config file
    if (string.empty()) {
      return;
    }

    // We need to add a wrapping object to make it valid JSON, otherwise ptree cannot parse it.
    jsonStream << "{\"prep_cmd\":" << string << "}";

    boost::property_tree::ptree jsonTree;
    try {
      boost::property_tree::read_json(jsonStream, jsonTree);
    } catch (const boost::property_tree::ptree_error &err) {
      // A malformed list must not stop the host: the Web UI is the tool that repairs it.
      BOOST_LOG(error) << "Ignoring malformed config option ["sv << name << "]: "sv << err.what();
      return;
    }

    for (auto &[_, prep_cmd] : jsonTree.get_child("prep_cmd"s)) {
      auto do_cmd = prep_cmd.get_optional<std::string>("do"s);
      auto undo_cmd = prep_cmd.get_optional<std::string>("undo"s);
      auto elevated = prep_cmd.get_optional<bool>("elevated"s);

      input.emplace_back(do_cmd.value_or(""), undo_cmd.value_or(""), elevated.value_or(false));
    }
  }

  void list_int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::vector<int> &input) {
    std::vector<std::string> list;
    list_string_f(vars, name, list);

    // check if list is empty, i.e. when the value doesn't exist in the config file
    if (list.empty()) {
      return;
    }

    // The framerate list must be cleared before adding values from the file configuration.
    // If the list is not cleared, then the specified parameters do not affect the behavior of the sunshine server.
    // That is, if you set only 30 fps in the configuration file, it will not work because by default, during initialization the list includes 10, 30, 60, 90 and 120 fps.
    input.clear();
    for (auto &el : list) {
      ::std::string_view val = el;

      // If value is something like: "756" instead of 756
      if (val.size() >= 2 && val[0] == '"') {
        val = val.substr(1, val.size() - 2);
      }

      int tmp;

      // If the integer is a hexadecimal
      if (val.size() >= 2 && val.substr(0, 2) == "0x"sv) {
        tmp = util::from_hex<int>(val.substr(2));
      } else {
        tmp = util::from_view(val);
      }
      input.emplace_back(tmp);
    }
  }

  void map_int_int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::unordered_map<int, int> &input) {
    std::vector<int> list;
    list_int_f(vars, name, list);

    // The list needs to be a multiple of 2
    if (list.size() % 2) {
      BOOST_LOG(warning) << "config: expected "sv << name << " to have a multiple of two elements --> not "sv << list.size();
      return;
    }

    int x = 0;
    while (x < list.size()) {
      auto key = list[x++];
      auto val = list[x++];

      input.emplace(key, val);
    }
  }

  int apply_flags(const char *line) {
    int ret = 0;
    while (*line != '\0') {
      switch (*line) {
        case '1':
          config::sunshine.flags[config::flag::FRESH_STATE].flip();
          break;
        default:
          BOOST_LOG(warning) << "config: Unrecognized flag: ["sv << *line << ']' << std::endl;
          ret = -1;
      }

      ++line;
    }

    return ret;
  }

  std::vector<::std::string_view> &get_supported_gamepad_options() {
    const auto &options = platf::supported_gamepads(nullptr);
    static std::vector<::std::string_view> opts = [&]() {
      std::vector<::std::string_view> result;
      result.reserve(options.size());
      for (const auto &option : options) {
        result.emplace_back(option.name);
      }
      return result;
    }();
    return opts;
  }

  std::string_view local_surface_name(video_t::local_surface_e surface) {
    switch (surface) {
      case video_t::local_surface_e::ar_glasses:
        return "ar_glasses"sv;
      case video_t::local_surface_e::shutter_monitor:
        return "shutter_monitor"sv;
      default:
        return "off"sv;
    }
  }

  std::string parse_local_ar_mode(std::unordered_map<std::string, std::string> &vars) {
    // local_ar_mode chooses the glasses' 3D source, as local_monitor_mode does for the shutter
    // monitor. sbs_reshade is the older switch for it and decides only when local_ar_mode is
    // absent.
    bool legacy_game = false;
    if (const auto legacy = vars.find("sbs_reshade"); legacy != vars.end()) {
      const auto parsed = parse_bool(std::move(legacy->second));
      legacy_game = parsed.value_or(false);
      if (!parsed.has_value()) {
        BOOST_LOG(warning) << "config: sbs_reshade must be enabled or disabled; reading it as disabled"sv;
      }
      vars.erase(legacy);
    }
    const std::string fallback = legacy_game ? "game" : "host";
    std::string mode = fallback;
    string_f(vars, "local_ar_mode", mode);
    if (mode != "host" && mode != "game") {
      BOOST_LOG(warning) << "config: local_ar_mode must be host or game; using "sv << fallback;
      return fallback;
    }
    return mode;
  }

  video_t::local_monitor_t parse_local_monitor_config(std::unordered_map<std::string, std::string> &vars, video_t::local_surface_e *surface) {
    video_t::local_monitor_t result;
    bool valid = true;
    const auto invalid = [&](const std::string &key) {
      valid = false;
      BOOST_LOG(warning) << "Local monitor presentation disabled by invalid "sv << key;
    };
    const auto boolean = [&](const std::string &key, bool &value) {
      const auto entry = vars.find(key);
      if (entry == vars.end()) {
        return;
      }
      if (const auto parsed = parse_bool(std::move(entry->second))) {
        value = *parsed;
      } else {
        invalid(key);
      }
      vars.erase(entry);
    };
    const auto integer = [&](const std::string &key, int &value, int minimum, int maximum) {
      const auto entry = vars.find(key);
      if (entry == vars.end()) {
        return;
      }
      const auto &text = entry->second;
      int parsed = 0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), parsed);
      if (error != std::errc {} || end != text.data() + text.size() || parsed < minimum || parsed > maximum) {
        invalid(key);
      } else {
        value = parsed;
      }
      vars.erase(entry);
    };

    // local_display_surface is the single choice of local surface. local_monitor_enabled is the
    // older switch for the shutter monitor and decides only when that choice is absent.
    bool legacy_monitor_enabled = false;
    if (const auto legacy = vars.find("local_monitor_enabled"); legacy != vars.end()) {
      legacy_monitor_enabled = parse_bool(std::move(legacy->second)).value_or(false);
      vars.erase(legacy);
    }
    auto chosen = legacy_monitor_enabled ? video_t::local_surface_e::shutter_monitor : video_t::local_surface_e::ar_glasses;
    std::string surface_text;
    string_f(vars, "local_display_surface", surface_text);
    if (surface_text == "off") {
      chosen = video_t::local_surface_e::off;
    } else if (surface_text == "ar_glasses") {
      chosen = video_t::local_surface_e::ar_glasses;
    } else if (surface_text == "shutter_monitor") {
      chosen = video_t::local_surface_e::shutter_monitor;
    } else if (!surface_text.empty()) {
      invalid("local_display_surface");
      chosen = video_t::local_surface_e::off;
    }
    result.enabled = chosen == video_t::local_surface_e::shutter_monitor;
    string_f(vars, "local_monitor_display_id", result.display_id);
    string_f(vars, "local_monitor_mode", result.mode);
    string_f(vars, "local_monitor_emitter_port", result.emitter_port);
    integer("local_monitor_ir_protocol", result.ir_protocol, 2, 6);
    integer("local_monitor_frame_delay_us", result.frame_delay_us, platf::open3d::limits::minimum_timing_us, platf::open3d::limits::maximum_timer1_interval_us);
    integer("local_monitor_frame_duration_us", result.frame_duration_us, platf::open3d::limits::minimum_timing_us, platf::open3d::limits::maximum_timer1_interval_us);
    integer("local_monitor_signal_spacing_us", result.signal_spacing_us, platf::open3d::limits::minimum_timing_us, platf::open3d::limits::maximum_signal_spacing_us);
    boolean("local_monitor_flip_eyes", result.flip_eyes);
    integer("local_monitor_eye_repeats", result.eye_repeats, 1, 4);
    boolean("local_monitor_emitter_averaging", result.emitter_averaging);
    const auto timing = platf::open3d::timing_limits(result.ir_protocol, result.signal_spacing_us);
    if (!timing) {
      invalid(platf::open3d::limits::finite_close_protocol(result.ir_protocol) ? "local_monitor_signal_spacing_us" : "local_monitor_ir_protocol");
    } else {
      if (result.frame_delay_us < timing->min_delay_us || result.frame_delay_us > timing->max_delay_us) {
        invalid("local_monitor_frame_delay_us");
      }
      if (result.frame_duration_us < timing->min_duration_us || result.frame_duration_us > timing->max_duration_us) {
        invalid("local_monitor_frame_duration_us");
      }
      if (result.frame_delay_us + result.frame_duration_us > timing->max_window_us) {
        invalid("local_monitor_frame_delay_us/local_monitor_frame_duration_us (combined shutter window exceeds emitter timer limit)");
      }
    }
    if (result.mode != "host" && result.mode != "game") {
      invalid("local_monitor_mode");
    }
    if (result.enabled && (result.display_id.empty() || result.emitter_port.empty())) {
      invalid("local_monitor_display_id/local_monitor_emitter_port");
    } else if (result.enabled && !platf::open3d::detail::normalize_port(result.emitter_port)) {
      invalid("local_monitor_emitter_port (expected a COM port such as COM4)");
    }
    result.enabled = result.enabled && valid;
    if (surface) {
      // A chosen monitor whose settings are invalid cannot start, and must not fall back to glasses.
      *surface = chosen == video_t::local_surface_e::shutter_monitor && !result.enabled ? video_t::local_surface_e::off : chosen;
    }
    return result;
  }

  void apply_config(std::unordered_map<std::string, std::string> &&vars) {
    // File parsing already removes retired options. Apply the same boundary to command-line
    // overrides so an old launch script is silent and cannot repopulate Web UI state.
    std::erase_if(vars, [](const auto &entry) {
      return is_retired_config_option(entry.first);
    });

    for (auto &[name, val] : vars) {
      BOOST_LOG(info) << "config: ["sv << name << "] -- ["sv << utf8ToAcp(val) << ']';
      modified_config_settings[name] = val;
    }

    int_between_f(vars, "nvenc_preset", video.nv.quality_preset, {1, 7});
    int_between_f(vars, "nvenc_vbv_increase", video.nv.vbv_percentage_increase, {0, 400});
    bool_f(vars, "nvenc_spatial_aq", video.nv.adaptive_quantization);
    bool_f(vars, "nvenc_hevc_unidirectional_b", video.nv.hevc_unidirectional_b);
    bool_f(vars, "nvenc_split_encode", video.nv.split_encode);
    generic_f(vars, "nvenc_twopass", video.nv.two_pass, nv::twopass_from_view);
    bool_f(vars, "nvenc_realtime_hags", video.nv_realtime_hags);
    bool_f(vars, "nvenc_opengl_vulkan_on_dxgi", video.nv_opengl_vulkan_on_dxgi);
    bool_f(vars, "nvenc_latency_over_power", video.nv_sunshine_high_power_mode);

    string_f(vars, "adapter_name", video.adapter_name);
    string_f(vars, "output_name", video.output_name);
    bool_f(vars, "local_ar_virtual_display_only", video.local_ar_virtual_display_only);
    video.local_ar_mode = parse_local_ar_mode(vars);

    video.local_monitor = parse_local_monitor_config(vars, &video.local_surface);

    int_f(vars, "max_bitrate", video.max_bitrate);
    double_between_f(vars, "minimum_fps_target", video.minimum_fps_target, {0.0, 1000.0});

    // Explicit SBS controls shared by live V2 and offline conversion. The removed legacy
    // evaluator's analysis/geometry keys (profiles, zero plane, subject shaping, adaptive pop,
    // EMA levers, dynamic depth sizing) no longer exist. Reload resets options.
    video.sbs = {};
    double_between_f(vars, "sbs_3d_pop_strength", video.sbs.pop_strength, {0.25, 2.0});
    {
      // Per-application Host 3D subtitle protection. Off for every application by default.
      std::string subtitle_apps;
      string_f(vars, std::string {platf::host3d_subtitle_apps::config_key}, subtitle_apps);
      platf::host3d_subtitle_apps::load(subtitle_apps);
    }
    int_between_f(vars, "sbs_3d_max_encode_width", video.sbs.max_encode_width, {256, 16384});
    video.sbs.max_encode_width &= ~3;

    path_f(vars, "pkey", nvhttp.pkey);
    path_f(vars, "cert", nvhttp.cert);
    string_f(vars, "sunshine_name", nvhttp.sunshine_name);
    path_f(vars, "log_path", config::sunshine.log_file);
    path_f(vars, "file_state", nvhttp.file_state);

    // Must be run after "file_state"
    config::sunshine.credentials_file = config::nvhttp.file_state;
    path_f(vars, "credentials_file", config::sunshine.credentials_file);

    list_prep_cmd_f(vars, "global_prep_cmd", config::sunshine.prep_cmds);

    string_f(vars, "audio_sink", audio.sink);
    string_f(vars, "virtual_sink", audio.virtual_sink);
    bool_f(vars, "microphone_enabled", audio.microphone_enabled);
    string_f(vars, "microphone_sink", audio.microphone_sink);

    string_restricted_f(vars, "origin_web_ui_allowed", nvhttp.origin_web_ui_allowed, {"pc"sv, "lan"sv, "wan"sv});

    int to = -1;
    int_between_f(vars, "ping_timeout", to, {-1, std::numeric_limits<int>::max()});
    if (to != -1) {
      stream.ping_timeout = std::chrono::milliseconds(to);
    }

    int session_resume_grace = -1;
    int_between_f(vars, "session_resume_grace", session_resume_grace, {0, 600000});
    if (session_resume_grace != -1) {
      stream.session_resume_grace = std::chrono::milliseconds(session_resume_grace);
    }

    {
      int packet_size_limit = 0;
      int_f(vars, "packetsize", packet_size_limit);
      if (packet_size_limit == 0 || ::stream::is_valid_video_packet_size(packet_size_limit)) {
        stream.packet_size_limit = packet_size_limit;
      } else {
        BOOST_LOG(warning) << "Ignoring invalid packetsize limit ["sv << packet_size_limit
                           << "]; use 0 or "sv << ::stream::VIDEO_PACKET_SIZE_MIN << '-'
                           << ::stream::VIDEO_PACKET_SIZE_MAX << '.';
        stream.packet_size_limit = 0;
      }
    }

    path_f(vars, "file_apps", stream.file_apps);
    if (!fs::exists(stream.file_apps.c_str())) {
      fs::copy_file(SUNSHINE_ASSETS_DIR "/apps.json", stream.file_apps);
      fs::permissions(
        stream.file_apps,
        fs::perms::owner_read | fs::perms::owner_write,
        fs::perm_options::add
      );
    }

    int_between_f(vars, "fec_percentage", stream.fec_percentage, {1, 255});

    map_int_int_f(vars, "keybindings"s, input.keybindings);

    to = std::numeric_limits<int>::min();
    int_f(vars, "back_button_timeout", to);

    if (to > std::numeric_limits<int>::min()) {
      input.back_button_timeout = std::chrono::milliseconds {to};
    }

    double repeat_frequency {0};
    double_between_f(vars, "key_repeat_frequency", repeat_frequency, {0, std::numeric_limits<double>::max()});

    if (repeat_frequency > 0) {
      config::input.key_repeat_period = std::chrono::duration<double> {1 / repeat_frequency};
    }

    to = -1;
    int_f(vars, "key_repeat_delay", to);
    if (to >= 0) {
      input.key_repeat_delay = std::chrono::milliseconds {to};
    }

    string_restricted_f(vars, "gamepad"s, input.gamepad, get_supported_gamepad_options());
    input.ds5_enabled = input.gamepad == "ds5";
    bool_f(vars, "ds5_audio_haptics", input.ds5_audio_haptics);
    bool_f(vars, "ds4_back_as_touchpad_click", input.ds4_back_as_touchpad_click);
    bool_f(vars, "motion_as_ds4", input.motion_as_ds4);
    bool_f(vars, "touchpad_as_ds4", input.touchpad_as_ds4);

    bool_f(vars, "always_send_scancodes", input.always_send_scancodes);

    bool_f(vars, "high_resolution_scrolling", input.high_resolution_scrolling);
    bool_f(vars, "native_pen_touch", input.native_pen_touch);
    bool_f(vars, "system_tray", sunshine.system_tray);
    bool_f(vars, "hide_tray_controls", sunshine.hide_tray_controls);
    bool_f(vars, "enable_pairing", sunshine.enable_pairing);
    bool_f(vars, "enable_discovery", sunshine.enable_discovery);
    bool_f(
      vars,
      "virtual_display_restart_explorer",
      sunshine.virtual_display_restart_explorer
    );
    bool_f(vars, "forward_rumble", input.forward_rumble);

    int port = sunshine.port;
    int_between_f(vars, "port"s, port, {1024 - nvhttp::PORT_HTTPS, 65535 - rtsp_stream::RTSP_SETUP_PORT});
    sunshine.port = (std::uint16_t) port;

    string_restricted_f(vars, "address_family", sunshine.address_family, {"ipv4"sv, "both"sv});
    {
      std::string bind_address;
      string_f(vars, "bind_address", bind_address);
      const auto address_family = net::af_from_enum_string(sunshine.address_family);
      if (net::is_valid_bind_address(bind_address, address_family)) {
        sunshine.bind_address = std::move(bind_address);
      } else {
        BOOST_LOG(error) << "Invalid bind_address ["sv << bind_address
                         << "]: it is not a valid "sv
                         << (address_family == net::IPV4 ? "IPv4"sv : "IPv6"sv)
                         << " address for address_family="sv << sunshine.address_family
                         << "; network startup will fail closed instead of listening on all interfaces."sv;
        // Preserve an explicit invalid restriction. Every listener will reject it rather than
        // translating a typo into the empty/wildcard setting and unexpectedly widening exposure.
        sunshine.bind_address = std::move(bind_address);
      }
    }

    string_restricted_f(vars, "locale", config::sunshine.locale, {
                                                                   "bg"sv,  // Bulgarian
                                                                   "cs"sv,  // Czech
                                                                   "de"sv,  // German
                                                                   "en"sv,  // English
                                                                   "en_GB"sv,  // English (UK)
                                                                   "en_US"sv,  // English (US)
                                                                   "es"sv,  // Spanish
                                                                   "fr"sv,  // French
                                                                   "hu"sv,  // Hungarian
                                                                   "it"sv,  // Italian
                                                                   "ja"sv,  // Japanese
                                                                   "ko"sv,  // Korean
                                                                   "pl"sv,  // Polish
                                                                   "pt"sv,  // Portuguese
                                                                   "pt_BR"sv,  // Portuguese (Brazilian)
                                                                   "ru"sv,  // Russian
                                                                   "sv"sv,  // Swedish
                                                                   "tr"sv,  // Turkish
                                                                   "uk"sv,  // Ukrainian
                                                                   "vi"sv,  // Vietnamese
                                                                   "zh"sv,  // Chinese
                                                                   "zh_TW"sv,  // Chinese (Traditional)
                                                                 });

    std::string log_level_string;
    string_f(vars, "min_log_level", log_level_string);

    if (!log_level_string.empty()) {
      if (log_level_string == "verbose"sv) {
        sunshine.min_log_level = 0;
      } else if (log_level_string == "debug"sv) {
        sunshine.min_log_level = 1;
      } else if (log_level_string == "info"sv) {
        sunshine.min_log_level = 2;
      } else if (log_level_string == "warning"sv) {
        sunshine.min_log_level = 3;
      } else if (log_level_string == "error"sv) {
        sunshine.min_log_level = 4;
      } else if (log_level_string == "fatal"sv) {
        sunshine.min_log_level = 5;
      } else if (log_level_string == "none"sv) {
        sunshine.min_log_level = 6;
      } else {
        // accept digit directly
        auto val = log_level_string[0];
        if (val >= '0' && val < '7') {
          sunshine.min_log_level = val - '0';
        }
      }
    }

    bool_f(vars, "diagnostics", sunshine.diagnostics_enabled);

    auto it = vars.find("flags"s);
    if (it != std::end(vars)) {
      apply_flags(it->second.c_str());

      vars.erase(it);
    }

    // Managed live by the Windows local AR-display controller and preserved here so it does not
    // appear as an unrecognized user-facing option during normal configuration parsing.
    vars.erase("ar_glass_devices");

    if (sunshine.min_log_level <= 3) {
      for (auto &[var, _] : vars) {
        std::cout << "Warning: Unrecognized configurable option ["sv << var << ']' << std::endl;
      }
    }
  }

  int parse(int argc, char *argv[]) {
    std::unordered_map<std::string, std::string> cmd_vars;
    bool shortcut_launch = false;
    bool service_admin_launch = false;

    for (auto x = 1; x < argc; ++x) {
      auto line = argv[x];

      if (line == "--help"sv) {
        logging::print_help(*argv);
        return 1;
      } else if (line == "--shortcut"sv) {
        shortcut_launch = true;
      } else if (line == "--shortcut-admin"sv) {
        service_admin_launch = true;
      } else if (*line == '-') {
        if (*(line + 1) == '-') {
          sunshine.cmd.name = line + 2;
          sunshine.cmd.argc = argc - x - 1;
          sunshine.cmd.argv = argv + x + 1;

          break;
        }
        if (apply_flags(line + 1)) {
          logging::print_help(*argv);
          return -1;
        }
      } else {
        auto line_end = line + strlen(line);

        auto pos = std::find(line, line_end, '=');
        if (pos == line_end) {
          sunshine.config_file = line;
        } else {
          TUPLE_EL(var, 1, parse_option(line, line_end));
          if (!var) {
            logging::print_help(*argv);
            return -1;
          }

          TUPLE_EL_REF(name, 0, *var);

          auto it = cmd_vars.find(name);
          if (it != std::end(cmd_vars)) {
            cmd_vars.erase(it);
          }

          cmd_vars.emplace(std::move(*var));
        }
      }
    }

    bool config_loaded = false;
    try {
      // Create appdata folder if it does not exist
      file_handler::make_directory(platf::appdata().string());

      // Create an empty config file if it does not exist.
      if (!fs::exists(sunshine.config_file)) {
        std::ofstream {sunshine.config_file};
      }

      // Read config file
      auto vars = parse_config(file_handler::read_file(sunshine.config_file.c_str()));

      for (auto &[name, value] : cmd_vars) {
        vars.insert_or_assign(std::move(name), std::move(value));
      }

      // Apply the config. Note: This will try to create any paths
      // referenced in the config, so we may receive exceptions if
      // the path is incorrect or inaccessible.
      apply_config(std::move(vars));
      config_loaded = true;
    } catch (const std::filesystem::filesystem_error &err) {
      BOOST_LOG(fatal) << "Failed to apply config: "sv << err.what();
    } catch (const boost::filesystem::filesystem_error &err) {
      BOOST_LOG(fatal) << "Failed to apply config: "sv << err.what();
    }

    // UCRT64 raises an access denied exception if launching from the shortcut
    // as non-admin and the config folder is not yet present; we can defer
    // so that service instance will do the work instead.

    if (!config_loaded && !shortcut_launch) {
      BOOST_LOG(fatal) << "To relaunch Sunshine 3D successfully, use the shortcut in the Start Menu. Do not run sunshine.exe manually."sv;
      std::this_thread::sleep_for(10s);
      return -1;
    }

    // We have to wait until the config is loaded to handle these launches,
    // because we need to have the correct base port loaded in our config.
    // Exception: UCRT64 shortcut_launch instances may have no config loaded due to
    // insufficient permissions to create folder; port defaults will be acceptable.
    if (service_admin_launch) {
      // This is a relaunch as admin to start the service
      service_ctrl::start_service();

      // Always return 1 to ensure Sunshine doesn't start normally
      return 1;
    }
    if (shortcut_launch) {
      if (!service_ctrl::is_service_running()) {
        // If the service isn't running, relaunch ourselves as admin to start it
        WCHAR executable[MAX_PATH];
        GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));

        SHELLEXECUTEINFOW shell_exec_info {};
        shell_exec_info.cbSize = sizeof(shell_exec_info);
        shell_exec_info.fMask = SEE_MASK_NOASYNC | SEE_MASK_NO_CONSOLE | SEE_MASK_NOCLOSEPROCESS;
        shell_exec_info.lpVerb = L"runas";
        shell_exec_info.lpFile = executable;
        shell_exec_info.lpParameters = L"--shortcut-admin";
        shell_exec_info.nShow = SW_NORMAL;
        if (!ShellExecuteExW(&shell_exec_info)) {
          auto winerr = GetLastError();
          BOOST_LOG(error) << "Failed executing shell command: " << winerr << std::endl;
          return 1;
        }

        // Wait for the elevated process to finish starting the service
        WaitForSingleObject(shell_exec_info.hProcess, INFINITE);
        CloseHandle(shell_exec_info.hProcess);

        // Wait for the UI to be ready for connections
        service_ctrl::wait_for_ui_ready();
      }

      // Launch the web UI
      launch_ui();

      // Always return 1 to ensure Sunshine doesn't start normally
      return 1;
    }

    return 0;
  }
}  // namespace config
