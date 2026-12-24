/**
 * @file src/config.h
 * @brief Declarations for the configuration of Sunshine.
 */
#pragma once

// standard includes
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// local includes
#include "nvenc/nvenc_config.h"
#include "focus_control.h"

namespace config {
  // Invalid tokens stay distinct from an explicit off for settings with stricter validation.
  [[nodiscard]] std::optional<bool> parse_bool(std::string value);

  inline constexpr bool default_local_ar_virtual_display_only = true;

  // Authenticated Host SBS V2 policy: the fixed inference-shape budget and the private
  // normalized-depth analysis and its health reduction. This calibration is not configurable; every
  // depth estimator (live, offline conversion, and the evaluation harness) uses these values.
  namespace host_sbs_v2_live_calibration {
    inline constexpr double depth_ema = 0.5;
    inline constexpr double edge_change = 0.05;
    inline constexpr double edge_gradient = 0.02;
    inline constexpr double edge_strength = 0.25;
    inline constexpr double minmax_ema = 0.18;
    inline constexpr int depth_short_side = 432;
    inline constexpr double depth_max_aspect = 4.0;
  }

  /// Range and initial value for live surfaces and remote streams.
  namespace host_sbs_pop_strength {
    inline constexpr double minimum = 1.5;
    inline constexpr double maximum = 3.5;
    inline constexpr double initial = 2.0;

    [[nodiscard]] constexpr bool valid(const double strength) noexcept {
      return strength >= minimum && strength <= maximum;
    }
  }  // namespace host_sbs_pop_strength

  /// Range and initial value of the Closer/Farther adjustment of a live conversion. Positive
  /// moves the picture toward the viewer.
  namespace host_sbs_zero_adjustment {
    inline constexpr double minimum = -0.20;
    inline constexpr double maximum = 0.80;
    inline constexpr double initial = 0.0;

    [[nodiscard]] constexpr bool valid(const double adjustment) noexcept {
      return adjustment >= minimum && adjustment <= maximum;
    }
  }  // namespace host_sbs_zero_adjustment

  // Commit both coordinates in one atomic operation, including diagonal gestures.
  struct stereo_position_t {
    float strength = static_cast<float>(host_sbs_pop_strength::initial);
    float zero_adjustment = 0.f;
    int volume_percent = -1;  ///< -1 keeps the original Pop-linked controls.
    bool operator==(const stereo_position_t &) const = default;
  };
  // One lock-free snapshot even when a diagonal drag and a Volume edit
  // arrive in the same encode slot. Wire adjustment steps are hundredths.
  class live_stereo_t {
    struct packed_t {
      float strength;
      std::int16_t zero;
      std::int16_t volume;
    };
    static_assert(std::atomic<packed_t>::is_always_lock_free);
    std::atomic<packed_t> value_;

    static packed_t pack(stereo_position_t p) noexcept {
      return {p.strength, static_cast<std::int16_t>(std::lround(p.zero_adjustment * 10000.f)), static_cast<std::int16_t>(p.volume_percent)};
    }
    static stereo_position_t unpack(packed_t p) noexcept {
      return {p.strength, p.zero / 10000.f, p.volume};
    }

  public:
    explicit live_stereo_t(stereo_position_t p = {}) noexcept: value_(pack(p)) {}
    stereo_position_t load(std::memory_order order = std::memory_order_seq_cst) const noexcept {
      return unpack(value_.load(order));
    }
    void store(stereo_position_t p, std::memory_order order = std::memory_order_seq_cst) noexcept {
      value_.store(pack(p), order);
    }
    stereo_position_t exchange(stereo_position_t p, std::memory_order order = std::memory_order_seq_cst) noexcept {
      return unpack(value_.exchange(pack(p), order));
    }
  };

  // track modified config options
  inline std::unordered_map<std::string, std::string> modified_config_settings;

  // A DA-V2 model identity. Host SBS resolves its sole authenticated production entry directly
  // from the generated Depth Coordinate V2 calibration contract.
  struct depth_model_info {
    std::string name;  ///< ONNX file stem and logical model key; TensorRT engines add a build-recipe suffix.
    std::string url;  ///< Public source of the model; part of its calibration identity. Nothing is downloaded.
  };

  struct video_t {
    nvenc::nvenc_config nv;
    bool nv_realtime_hags;
    bool nv_opengl_vulkan_on_dxgi;
    bool nv_sunshine_high_power_mode;

    std::string adapter_name;
    std::string output_name;
    // Keep a local AR session's private source as the only interactive display while preserving
    // the glasses output required for scanout.
    bool local_ar_virtual_display_only;
    std::string local_ar_mode = "host";  ///< The glasses' 3D source: host = Host 3D, game = Game 3D stereo.

    struct local_monitor_t {
      bool enabled = false;
      std::string display_id;  ///< Exact physical Windows monitor device path, not a recyclable DISPLAY number.
      std::string mode = "host";  ///< host = Host AI 3D, game = Game 3D stereo source.
      std::string emitter_port;
      int ir_protocol = 6;  ///< Finite PC-serial shutter windows support protocols 2, 4, 5, and 6.
      int frame_delay_us = 500;  ///< Protocol-specific pulse and timer bounds are validated together.
      int frame_duration_us = 2000;
      int signal_spacing_us = 30;  ///< Must leave room for the protocol's longest IR token.
      bool flip_eyes = false;
      int eye_repeats = 1;  ///< Number of physical refreshes assigned to each eye.
      bool emitter_averaging = false;  ///< The emitter keeps an even rhythm and eye commands only correct it.
    };

    local_monitor_t local_monitor;

    /// The one local presentation surface this host may start. A remote session is always the
    /// remote device and is not part of this choice.
    enum class local_surface_e {
      off,
      ar_glasses,
      shutter_monitor,
    };
    local_surface_e local_surface = local_surface_e::ar_glasses;

    int max_bitrate;  // Maximum bitrate, sets ceiling in kbps for bitrate requested from client
    double minimum_fps_target;  ///< Lowest framerate used when streaming. Range 0-1000; 0 = max(one fifth of the requested rate, 10 FPS). Never above the requested rate.

    // Sunshine-generated live/offline geometry uses the Depth Coordinate V2 pipeline with its
    // fixed calibration. A session's Game 3D route is its sbs_mode, not a setting here.
    struct sbs_t {
      double pop_strength = 1.75;  ///< Literal V2 stereo strength a conversion starts with. No setting changes it: the evaluator keeps it, a Web UI conversion uses host_sbs_pop_strength::initial, a live conversion follows live_pop_strength.
      float zero_adjustment = 0.f;
      int volume_percent = -1;
      /// Whoever presents a live Host 3D conversion owns its strength and may change it while
      /// the conversion runs: the client of a remote stream, or the web UI's slider of a local
      /// surface. Empty for the evaluator and the offline pass.
      std::shared_ptr<live_stereo_t> live_pop_strength;
      /// The same owner's Game 3D strength, in the same range. It does not set a separation: the
      /// add-on multiplies the game's own strength by this / 1.75.
      std::shared_ptr<live_stereo_t> live_game_strength;
      // Session-only Focus output: 0 ordinary, 1 people in focus over a blurred background.
      std::shared_ptr<focus_control_t> live_focus;
      bool volume = false;  ///< Opt-in local relief on continuous depth surfaces, fixed for an estimator's lifetime.
      int max_encode_width = 8192;  ///< Configured packed Host SBS width cap. Output also respects both runtime NVENC axes (RTX 5080: H.264 4096x4096, HEVC/AV1 8192x8192) with aspect-preserving scaling.
    };

    sbs_t sbs;

    // Each local surface keeps its own Host 3D strength. Its slider in the web UI changes it
    // while 3D runs, so it is read from here only at start-up.
    double local_ar_pop_strength = host_sbs_pop_strength::initial;
    double local_monitor_pop_strength = host_sbs_pop_strength::initial;
    // Each local surface also keeps its own Closer/Farther adjustment, changed the same way.
    int local_ar_volume_percent = 100;
    int local_monitor_volume_percent = 100;
    double local_ar_zero_adjustment = host_sbs_zero_adjustment::initial;
    double local_monitor_zero_adjustment = host_sbs_zero_adjustment::initial;
  };

  // Consume this surface's keys together so invalid timing or mode cannot accidentally activate it.
  // local_display_surface chooses the local surface; the monitor is enabled only when it is chosen
  // and its settings are valid. The effective choice is written to surface when it is given.
  video_t::local_monitor_t parse_local_monitor_config(std::unordered_map<std::string, std::string> &vars, video_t::local_surface_e *surface = nullptr);
  /** The glasses' saved 3D source, host or game, from local_ar_mode or its older name sbs_reshade. */
  std::string parse_local_ar_mode(std::unordered_map<std::string, std::string> &vars);
  std::string_view local_surface_name(video_t::local_surface_e surface);
  /** The name a log gives a local session: one on a shutter monitor, or one on AR glasses. */
  constexpr std::string_view local_session_label(bool shutter_monitor) {
    return shutter_monitor ? "Local monitor" : "Local AR";
  }
  /** The same name inside a sentence. */
  constexpr std::string_view local_session_noun(bool shutter_monitor) {
    return shutter_monitor ? "local monitor" : "local AR";
  }

  struct audio_t {
    std::string sink;
    std::string virtual_sink;
    bool microphone_enabled = false;
    std::string microphone_sink;
  };

  struct stream_t {
    std::chrono::milliseconds ping_timeout;

    // Retain the launched app, virtual display, and process-wide streaming setup after the
    // remote client disconnects so a transient reconnect can resume without rebuilding state.
    std::chrono::milliseconds session_resume_grace;

    std::string file_apps;

    int fec_percentage;

    // Optional ceiling for the client-requested video packet size. Zero disables the ceiling.
    int packet_size_limit;
  };

  struct nvhttp_t {
    // Could be any of the following values:
    // pc|lan|wan
    std::string origin_web_ui_allowed;

    std::string pkey;
    std::string cert;

    std::string sunshine_name;

    std::string file_state;
  };

  struct input_t {
    std::unordered_map<int, int> keybindings;

    std::chrono::milliseconds back_button_timeout;
    std::chrono::milliseconds key_repeat_delay;
    std::chrono::duration<double> key_repeat_period;

    std::string gamepad;
    bool ds4_back_as_touchpad_click;
    bool motion_as_ds4;
    bool touchpad_as_ds4;

    bool always_send_scancodes;

    bool high_resolution_scrolling;
    bool native_pen_touch;

    bool forward_rumble;
    // Derived from the explicit gamepad selection; auto keeps the ViGEm path.
    bool ds5_enabled = false;
    bool ds5_audio_haptics = true;
  };

  namespace flag {
    enum flag_e : std::size_t {
      FRESH_STATE = 0,  ///< Do not load or save state
      FLAG_SIZE  ///< Number of flags
    };
  }  // namespace flag

  struct prep_cmd_t {
    prep_cmd_t(std::string &&do_cmd, std::string &&undo_cmd, bool &&elevated):
        do_cmd(std::move(do_cmd)),
        undo_cmd(std::move(undo_cmd)),
        elevated(std::move(elevated)) {
    }

    explicit prep_cmd_t(std::string &&do_cmd, bool &&elevated):
        do_cmd(std::move(do_cmd)),
        elevated(std::move(elevated)) {
    }

    std::string do_cmd;
    std::string undo_cmd;
    bool elevated;
  };

  inline constexpr bool default_virtual_display_restart_explorer = false;

  struct sunshine_t {
    bool hide_tray_controls;
    bool enable_pairing;
    bool enable_discovery;
    bool virtual_display_restart_explorer;
    std::string locale;
    int min_log_level;
    bool diagnostics_enabled;
    std::bitset<flag::FLAG_SIZE> flags;
    std::string credentials_file;

    std::string username;
    std::string password;
    std::string salt;

    std::string config_file;

    struct cmd_t {
      std::string name;
      int argc;
      char **argv;
    } cmd;

    std::uint16_t port;
    std::string address_family;
    std::string bind_address;

    std::string log_file;
    bool system_tray;
    std::vector<prep_cmd_t> prep_cmds;
  };

  extern video_t video;
  extern audio_t audio;
  extern stream_t stream;
  extern nvhttp_t nvhttp;
  extern input_t input;
  extern sunshine_t sunshine;

  int parse(int argc, char *argv[]);
  [[nodiscard]] bool is_retired_config_option(std::string_view name);
  std::unordered_map<std::string, std::string> parse_config(const std::string_view &file_content);
}  // namespace config
