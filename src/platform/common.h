/**
 * @file src/platform/common.h
 * @brief Declarations for common platform specific utilities.
 */
#pragma once

// standard includes
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>

// lib includes
#include <boost/core/noncopyable.hpp>

// local includes
#include "src/config.h"
#include "src/logging.h"
#include "src/native_encode_owner.h"
#include "src/stream_gamma.h"
#include "src/thread_safe.h"
#include "src/utility.h"
#include "src/video_colorspace.h"

extern "C" {
#include <moonlight-common-c/src/Limelight.h>
}

using namespace std::literals;

struct sockaddr;

// Forward declarations of boost classes to avoid having to include boost headers
// here, which results in issues with Windows.h and WinSock2.h include order.
namespace boost {
  namespace asio {
    namespace ip {
      class address;
    }  // namespace ip
  }  // namespace asio

  namespace filesystem {
    class path;
  }

  namespace process::inline v1 {
    class child;
    class group;
    template<typename Char>
    class basic_environment;
    typedef basic_environment<char> environment;
  }  // namespace process::inline v1
}  // namespace boost
namespace video {
  struct config_t;
}  // namespace video

namespace nvenc {
  class nvenc_base;
}

namespace platf {
  class capture_display_retirement_t;

  // Limited by bits in activeGamepadMask
  constexpr auto MAX_GAMEPADS = 16;
  constexpr std::uint16_t DS5_HAPTICS_PCM_CAPABILITY = 0x200;

  constexpr std::uint32_t DPAD_UP = 0x0001;
  constexpr std::uint32_t DPAD_DOWN = 0x0002;
  constexpr std::uint32_t DPAD_LEFT = 0x0004;
  constexpr std::uint32_t DPAD_RIGHT = 0x0008;
  constexpr std::uint32_t START = 0x0010;
  constexpr std::uint32_t BACK = 0x0020;
  constexpr std::uint32_t LEFT_STICK = 0x0040;
  constexpr std::uint32_t RIGHT_STICK = 0x0080;
  constexpr std::uint32_t LEFT_BUTTON = 0x0100;
  constexpr std::uint32_t RIGHT_BUTTON = 0x0200;
  constexpr std::uint32_t HOME = 0x0400;
  constexpr std::uint32_t A = 0x1000;
  constexpr std::uint32_t B = 0x2000;
  constexpr std::uint32_t X = 0x4000;
  constexpr std::uint32_t Y = 0x8000;
  constexpr std::uint32_t PADDLE1 = 0x010000;
  constexpr std::uint32_t PADDLE2 = 0x020000;
  constexpr std::uint32_t PADDLE3 = 0x040000;
  constexpr std::uint32_t PADDLE4 = 0x080000;
  constexpr std::uint32_t TOUCHPAD_BUTTON = 0x100000;
  constexpr std::uint32_t MISC_BUTTON = 0x200000;

  struct supported_gamepad_t {
    std::string name;
    bool is_enabled;
    std::string reason_disabled;
  };

  enum class gamepad_feedback_e {
    rumble,  ///< Rumble
    set_motion_event_state,  ///< Set motion event state
    set_rgb_led,  ///< Set RGB LED
    set_adaptive_triggers,  ///< Set adaptive triggers
    ds5_haptics_pcm,  ///< Game-authored stereo actuator PCM
  };

  struct gamepad_feedback_msg_t {
    static gamepad_feedback_msg_t make_rumble(std::uint16_t id, std::uint16_t lowfreq, std::uint16_t highfreq) {
      gamepad_feedback_msg_t msg;
      msg.type = gamepad_feedback_e::rumble;
      msg.id = id;
      msg.data.rumble = {lowfreq, highfreq};
      return msg;
    }

    static gamepad_feedback_msg_t make_motion_event_state(std::uint16_t id, std::uint8_t motion_type, std::uint16_t report_rate) {
      gamepad_feedback_msg_t msg;
      msg.type = gamepad_feedback_e::set_motion_event_state;
      msg.id = id;
      msg.data.motion_event_state.motion_type = motion_type;
      msg.data.motion_event_state.report_rate = report_rate;
      return msg;
    }

    static gamepad_feedback_msg_t make_rgb_led(std::uint16_t id, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
      gamepad_feedback_msg_t msg;
      msg.type = gamepad_feedback_e::set_rgb_led;
      msg.id = id;
      msg.data.rgb_led = {r, g, b};
      return msg;
    }

    static gamepad_feedback_msg_t make_adaptive_triggers(std::uint16_t id, uint8_t event_flags, uint8_t type_left, uint8_t type_right, const std::array<uint8_t, 10> &left, const std::array<uint8_t, 10> &right) {
      gamepad_feedback_msg_t msg;
      msg.type = gamepad_feedback_e::set_adaptive_triggers;
      msg.id = id;
      msg.data.adaptive_triggers = {.event_flags = event_flags, .type_left = type_left, .type_right = type_right, .left = left, .right = right};
      return msg;
    }

    static gamepad_feedback_msg_t make_ds5_haptics_pcm(
      std::uint16_t id,
      std::uint8_t flags,
      std::uint16_t frame_count,
      std::uint32_t sequence,
      std::uint64_t presentation_time_us,
      const std::uint8_t *pcm,
      std::size_t pcm_size
    ) {
      gamepad_feedback_msg_t msg {};
      msg.type = gamepad_feedback_e::ds5_haptics_pcm;
      msg.id = id;
      msg.data.ds5_haptics = {};
      auto &data = msg.data.ds5_haptics;
      data.flags = flags;
      data.frame_count = frame_count;
      data.sequence = sequence;
      data.presentation_time_us = presentation_time_us;
      if (frame_count > 240 || pcm_size != static_cast<std::size_t>(frame_count) * 4 || (pcm_size != 0 && pcm == nullptr)) {
        data.frame_count = UINT16_MAX;  // Rejected by the control serializer.
      } else if (pcm_size != 0) {
        std::copy_n(pcm, pcm_size, data.pcm.begin());
      }
      return msg;
    }

    gamepad_feedback_e type;
    std::uint16_t id;

    union {
      struct {
        std::uint16_t lowfreq;
        std::uint16_t highfreq;
      } rumble;

      struct {
        std::uint16_t report_rate;
        std::uint8_t motion_type;
      } motion_event_state;

      struct {
        std::uint8_t r;
        std::uint8_t g;
        std::uint8_t b;
      } rgb_led;

      struct {
        uint16_t controllerNumber;
        uint8_t event_flags;
        uint8_t type_left;
        uint8_t type_right;
        std::array<uint8_t, 10> left;
        std::array<uint8_t, 10> right;
      } adaptive_triggers;

      struct {
        std::uint8_t flags;
        std::uint16_t frame_count;
        std::uint32_t sequence;
        std::uint64_t presentation_time_us;
        std::array<std::uint8_t, 240 * 4> pcm;
      } ds5_haptics;
    } data;
  };

  using feedback_queue_t = safe::mail_raw_t::queue_t<gamepad_feedback_msg_t>;

  namespace speaker {
    enum speaker_e {
      FRONT_LEFT,  ///< Front left
      FRONT_RIGHT,  ///< Front right
      FRONT_CENTER,  ///< Front center
      LOW_FREQUENCY,  ///< Low frequency
      BACK_LEFT,  ///< Back left
      BACK_RIGHT,  ///< Back right
      SIDE_LEFT,  ///< Side left
      SIDE_RIGHT,  ///< Side right
      MAX_SPEAKERS,  ///< Maximum number of speakers
    };

    constexpr std::uint8_t map_stereo[] {
      FRONT_LEFT,
      FRONT_RIGHT
    };
    constexpr std::uint8_t map_surround51[] {
      FRONT_LEFT,
      FRONT_RIGHT,
      FRONT_CENTER,
      LOW_FREQUENCY,
      BACK_LEFT,
      BACK_RIGHT,
    };
    constexpr std::uint8_t map_surround71[] {
      FRONT_LEFT,
      FRONT_RIGHT,
      FRONT_CENTER,
      LOW_FREQUENCY,
      BACK_LEFT,
      BACK_RIGHT,
      SIDE_LEFT,
      SIDE_RIGHT,
    };
  }  // namespace speaker

  enum class pix_fmt_e {
    nv12,  ///< NV12
    p010,  ///< P010
    unknown  ///< Unknown
  };

  inline std::string_view from_pix_fmt(pix_fmt_e pix_fmt) {
    using namespace std::literals;
#define _CONVERT(x) \
  case pix_fmt_e::x: \
    return #x##sv
    switch (pix_fmt) {
      _CONVERT(nv12);
      _CONVERT(p010);
      _CONVERT(unknown);
    }
#undef _CONVERT

    return "unknown"sv;
  }

  // Dimensions for touchscreen input
  struct touch_port_t {
    int offset_x, offset_y;
    int width, height;
  };

  // These values must match Limelight-internal.h's SS_FF_* constants!
  namespace platform_caps {
    typedef uint32_t caps_t;

    constexpr caps_t pen_touch = 0x01;  // Pen and touch events
    constexpr caps_t controller_touch = 0x02;  // Controller touch events
    constexpr caps_t ds5_haptics_pcm = 0x80;
    constexpr caps_t focus_hdr_v1 = 0x00800000;  // Host composites the defocused scene before HDR encoding.
    constexpr caps_t focus_status_v2 = 0x00400000;
    constexpr caps_t focus_v1 = 0x01000000;
    // Game provider status v1 and atomic-v2 modes 2/3; requires atomic_presentation_v2.
    constexpr caps_t game_provider_v1 = 0x02000000;
    constexpr caps_t ds5_haptics_capabilities_v2 = 0x08000000;
    // Negotiated exact retained encoder-input token in short video-frame header bytes 6..7.
    constexpr caps_t source_frame_id_v1 = 0x10000000;
    // Correlated 0x3007/0x3008 atomic presentation v2 (Host SBS + quality).
    constexpr caps_t atomic_presentation_v2 = 0x20000000;
    // Sunshine 3D encrypted Host-SBS telemetry extension (0x3009/0x300A).
    constexpr caps_t host_sbs_telemetry_v2 = 0x40000000;
  };  // namespace platform_caps

  struct gamepad_state_t {
    std::uint32_t buttonFlags;
    std::uint8_t lt;
    std::uint8_t rt;
    std::int16_t lsX;
    std::int16_t lsY;
    std::int16_t rsX;
    std::int16_t rsY;
  };

  struct gamepad_id_t {
    // The global index is used when looking up gamepads in the platform's
    // gamepad array. It identifies gamepads uniquely among all clients.
    int globalIndex;

    // The client-relative index is the controller number as reported by the
    // client. It must be used when communicating back to the client via
    // the input feedback queue.
    std::uint8_t clientRelativeIndex;
  };

  struct gamepad_arrival_t {
    std::uint8_t type;
    std::uint16_t capabilities;
    std::uint32_t supportedButtons;
    // Waveforms must never evict controller state or stop-rumble messages.
    feedback_queue_t haptics_feedback_queue;
  };

  struct gamepad_touch_t {
    gamepad_id_t id;
    std::uint8_t eventType;
    std::uint32_t pointerId;
    float x;
    float y;
    float pressure;
  };

  struct gamepad_motion_t {
    gamepad_id_t id;
    std::uint8_t motionType;

    // Accel: m/s^2
    // Gyro: deg/s
    float x;
    float y;
    float z;
  };

  struct gamepad_battery_t {
    gamepad_id_t id;
    std::uint8_t state;
    std::uint8_t percentage;
  };

  struct touch_input_t {
    std::uint8_t eventType;
    std::uint16_t rotation;  // Degrees (0..360) or LI_ROT_UNKNOWN
    std::uint32_t pointerId;
    float x;
    float y;
    float pressureOrDistance;  // Distance for hover and pressure for contact
    float contactAreaMajor;
    float contactAreaMinor;
  };

  struct pen_input_t {
    std::uint8_t eventType;
    std::uint8_t toolType;
    std::uint8_t penButtons;
    std::uint8_t tilt;  // Degrees (0..90) or LI_TILT_UNKNOWN
    std::uint16_t rotation;  // Degrees (0..360) or LI_ROT_UNKNOWN
    float x;
    float y;
    float pressureOrDistance;  // Distance for hover and pressure for contact
  };

  class deinit_t {
  public:
    virtual ~deinit_t() = default;
  };

  struct img_t: std::enable_shared_from_this<img_t> {
  public:
    img_t() = default;

    img_t(img_t &&) = delete;
    img_t(const img_t &) = delete;
    img_t &operator=(img_t &&) = delete;
    img_t &operator=(const img_t &) = delete;

    std::uint8_t *data {};
    std::int32_t width {};
    std::int32_t height {};
    std::int32_t pixel_pitch {};
    std::int32_t row_pitch {};

    std::optional<std::chrono::steady_clock::time_point> frame_timestamp;
    // Timestamp of the captured desktop/content pixels, excluding cursor-only updates. Capture
    // backends that cannot distinguish the two may leave this empty or equal to frame_timestamp.
    std::optional<std::chrono::steady_clock::time_point> content_timestamp;
    // Optional diagnostic handoff time. Populated only with diagnostics enabled; never used to
    // pace, match, reuse, or timestamp production pixels.
    std::optional<std::chrono::steady_clock::time_point> diagnostic_capture_ready_timestamp;

    // Set by a capture that did not copy the desktop because an encoder was converting an external
    // provider's frames instead. The image carries only its timestamps and cursor metadata; no
    // converter may read its pixels. Image pools reset both flags when they hand out an image.
    bool pixels_skipped = false;
    // False for such an image whose cursor did not change: it carries nothing new, so the encode
    // loop retains it as the newest source without converting it.
    bool conversion_needed = true;

    virtual ~img_t() = default;
  };

  struct sink_t {
    // Play on host PC
    std::string host;

    // On macOS and Windows, it is not possible to create a virtual sink
    // Therefore, it is optional
    struct null_t {
      std::string stereo;
      std::string surround51;
      std::string surround71;
    };

    std::optional<null_t> null;
  };

  struct nvenc_encode_device_t {
    virtual ~nvenc_encode_device_t() = default;

    virtual int convert(platf::img_t &img) = 0;

    // Only the encoder thread changes stream color. Unsupported devices keep identity.
    virtual bool set_stream_gamma(video::stream_gamma_mode_e mode) {
      return mode == video::stream_gamma_mode_e::windows_default;
    }

    virtual video::stream_gamma_mode_e stream_gamma_mode() const {
      return video::stream_gamma_mode_e::windows_default;
    }

    virtual float stream_gamma_white_nits() const {
      return 203.0f;
    }

    /** Convert one captured frame with an encode-cadence target owned by the video loop.
     *
     * Ordinary devices ignore the target. Windows Host SBS uses it only to bound an optional
     * completion query; the capture/content timestamps remain pixel identities, never deadlines.
     */
    virtual int convert_with_encode_target(
      platf::img_t &img,
      std::chrono::steady_clock::time_point next_encode_target
    ) {
      (void) next_encode_target;
      return convert(img);
    }

    /** Timestamp of the desktop/content pixels in the most recently converted encoder input.
     *
     * This is deliberately independent from the presentation/cadence timestamp carried by the
     * encode loop. A converter may render an older matched Host SBS source, repeat its previous
     * output, or composite a cursor update over retained desktop pixels.
     */
    virtual std::optional<std::chrono::steady_clock::time_point> rendered_content_timestamp() const {
      return std::nullopt;
    }

    /** True when the retained source must be converted once more to consume asynchronous work.
     * The encode loop uses this only after capture has gone idle; ordinary devices remain false.
     */
    virtual bool needs_conversion_poll() const {
      return false;
    }

    /** A new Host AI depth setting can ride the next capture. Already submitted work,
     * including a retry of that setting, still uses the ordinary conversion poll. */
    virtual bool depth_edit_pending() const {
      return false;
    }

    /** Lets work that the last conversion left pending go on until `deadline`, on the encode
     * thread, between that conversion and the next.
     *
     * A converter whose asynchronous work advances only when it is polled would otherwise leave
     * that work standing until the next capture arrives. The call draws and encodes nothing and
     * hands no result to anyone: the next conversion finds the work further along. It may block
     * until `deadline`, so the caller passes the moment by which it expects the next capture.
     * Returns true when the retained source should be converted again at once: that work is
     * finished and its picture can be delivered without waiting, or the last conversion delivered
     * an older picture and left the work of this source to the next one.
     */
    virtual bool advance_pending_conversion(std::chrono::steady_clock::time_point deadline) {
      return false;
    }

    /** True when the most recent convert() drew the previous picture again because the picture
     * of its own capture is still being made. That earlier picture has already been encoded, and
     * the pending one follows, so the encode loop sends nothing for this conversion.
     */
    virtual bool conversion_repeats_pending_picture() const {
      return false;
    }

    /** Install the encode loop's wake for converters with an independent external source.
     *
     * The converter may call `wake` from any thread when that source finishes a frame. The owner
     * promises to convert when woken, on new captures and at least once per minimum-FPS keepalive,
     * so such a converter need not request conversion polls at stream cadence. Others ignore it.
     */
    virtual void set_external_frame_wake(std::function<void()> wake) {
      (void) wake;
    }

    /** True while conversion shows a frame of a live independent external source whose next frame
     * may finish at any moment. The encode loop then re-checks needs_conversion_poll() at short
     * intervals once a new frame may be due, so a late or lost wake cannot leave a finished frame
     * waiting. Others are never held.
     */
    virtual bool external_frame_held() const {
      return false;
    }

    /** True while a converter with an independent external source draws the captured picture with
     * the host's own asynchronous work instead, as it does for a Game 3D text game. The encode
     * loop then serves every capture and every finished piece of that work at once, as it does
     * for desktop Host SBS, and not at the provider's poll targets, which would hold each frame
     * for several stream intervals. Others are never.
     */
    virtual bool capture_paced() const {
      return false;
    }

    /** The encoder finished consuming the most recent conversion; release its inputs early. */
    virtual void encoder_consumed_input() {}

    /** True when the most recent convert() left the encoder input unchanged: its image carried
     * only metadata for pixels an external provider owned, and that provider no longer owns the
     * output. The encode loop then has nothing new to encode for it.
     */
    virtual bool conversion_kept_input() const {
      return false;
    }

    virtual nvenc::nvenc_base &encoder() = 0;

    video::sunshine_colorspace_t colorspace;
    std::optional<SS_HDR_METADATA> hdr_metadata;
  };

  enum class capture_e : int {
    ok,  ///< Success
    reinit,  ///< Need to reinitialize
    timeout,  ///< Timeout
    interrupted,  ///< Capture was interrupted
    error  ///< Error
  };

  enum class capture_backend_e : std::uint8_t {
    ddup,
    wgc,
  };

  /**
   * What display() does when Desktop Duplication is refused because the capture thread could
   * not join the input desktop, as during a switch to or from the lock screen or a UAC prompt.
   */
  enum class denied_desktop_e : std::uint8_t {
    defer,  ///< Return no display. The caller retries until the desktop is back and keeps its backend.
    fall_back,  ///< Wait briefly, then open the other backend. The caller has no retry of its own.
  };

  namespace detail {
    inline std::atomic<std::uint64_t> display_change_epoch {0};
    // steady_clock ticks of the newest change; zero until the first one.
    inline std::atomic<std::chrono::steady_clock::rep> display_change_time {0};
  }  // namespace detail

  /**
   * Count of display-mode changes this process has observed: Windows display-change
   * notifications, host-applied virtual-display mode changes, and host Advanced Color (HDR/WCG)
   * requests, which restart Desktop Duplication without a mode change. Two samples bracket a
   * capture attempt; a different value means such a change can explain that attempt's restart.
   */
  [[nodiscard]] inline std::uint64_t display_change_epoch() noexcept {
    return detail::display_change_epoch.load(std::memory_order_acquire);
  }

  /** Record one observed or host-applied display-mode change. */
  inline void note_display_change() noexcept {
    detail::display_change_time.store(
      std::chrono::steady_clock::now().time_since_epoch().count(),
      std::memory_order_release
    );
    detail::display_change_epoch.fetch_add(1, std::memory_order_acq_rel);
  }

  /**
   * Time since the newest display-mode change, or nothing when this process has seen none. One
   * change keeps invalidating Desktop Duplication for a moment after its notification, so capture
   * failover also reads how recent the change is.
   */
  [[nodiscard]] inline std::optional<std::chrono::steady_clock::duration> time_since_display_change() noexcept {
    const auto changed = detail::display_change_time.load(std::memory_order_acquire);
    if (changed == 0) {
      return std::nullopt;
    }
    return std::chrono::steady_clock::now() - std::chrono::steady_clock::time_point {std::chrono::steady_clock::duration {changed}};
  }

  class display_t {
  public:
    /**
     * @brief Callback for when a new image is ready.
     * When display has a new image ready or a timeout occurs, this callback will be called with the image.
     * If a frame was captured, frame_captured will be true. If a timeout occurred, it will be false.
     * @retval true On success
     * @retval false On break request
     */
    using push_captured_image_cb_t = std::function<bool(std::shared_ptr<img_t> &&img, bool frame_captured)>;

    /**
     * @brief Get free image from pool.
     * Calls must be synchronized.
     * Blocks until there is free image in the pool or capture is interrupted.
     * @retval true On success, img_out contains free image
     * @retval false When capture has been interrupted, img_out contains nullptr
     */
    using pull_free_image_cb_t = std::function<bool(std::shared_ptr<img_t> &img_out)>;

    display_t() noexcept = default;

    /**
     * @brief Capture a frame.
     * @param push_captured_image_cb The callback that is called with captured image,
     * must be called from the same thread as capture()
     * @param pull_free_image_cb Capture backends call this callback to get empty image from the pool.
     * If backend uses multiple threads, calls to this callback must be synchronized.
     * Calls to this callback and push_captured_image_cb must be synchronized as well.
     * @param cursor A pointer to the flag that indicates whether the cursor should be captured as well.
     * @retval capture_e::ok When stopping
     * @retval capture_e::error On error
     * @retval capture_e::reinit When need of reinitialization
     */
    virtual capture_e capture(const push_captured_image_cb_t &push_captured_image_cb, const pull_free_image_cb_t &pull_free_image_cb, bool *cursor) = 0;

    /** Return the Windows capture implementation backing this display. */
    virtual capture_backend_e capture_backend() const noexcept {
      return capture_backend_e::ddup;
    }

    /**
     * @brief Publish a new client frame rate to a capture session that is already running.
     * Called from the encode thread when the client changes the stream cadence mid-stream
     * (0x3007), so implementations must be safe to call concurrently with capture().
     * @param framerate Whole frames per second.
     * @param framerate_x100 Exact rate in hundredths of a hertz, or 0 when it is not known.
     */
    virtual void set_client_frame_rate(int framerate, int framerate_x100) {
    }

    virtual std::shared_ptr<img_t> alloc_img() = 0;

    virtual int dummy_img(img_t *img) = 0;

    /** Return a fully initialized backend; partial construction retires through its owner. */
    virtual native_encode_owner_t make_nvenc_encode_device(
      const video::config_t &,
      const video::sunshine_colorspace_t &
    ) {
      return {};
    }

    virtual bool is_hdr() {
      return false;
    }

    virtual bool get_hdr_metadata(SS_HDR_METADATA &metadata) {
      std::memset(&metadata, 0, sizeof(metadata));
      return false;
    }

    /**
     * @brief Check that a given codec is supported by the display device.
     * @param name The platform encoder codec name.
     * @param config The codec configuration.
     * @return `true` if supported, `false` otherwise.
     */
    virtual bool is_codec_supported(std::string_view name, const ::video::config_t &config) {
      return true;
    }

    virtual ~display_t() = default;

    // Offsets for when streaming a specific monitor. By default, they are 0.
    int offset_x {0}, offset_y {0};
    int env_width {0}, env_height {0};

    int width {0}, height {0};

  protected:
    // Diagnostics-only capture timing; the logger is a no-op when diagnostics are disabled.
    logging::time_delta_periodic_logger sleep_overshoot_logger = {info, "Frame capture sleep overshoot"};
  };

  class mic_t {
  public:
    /**
     * Fill a caller-owned PCM frame whose extent is fixed for this call. Never retain the
     * borrowed storage or resize it. `ok` means the entire frame was written; on any other
     * result, the caller must not publish the frame's contents.
     */
    virtual capture_e sample(std::span<float> frame_buffer) = 0;

    virtual ~mic_t() = default;
  };

  class audio_control_t {
  public:
    virtual int set_sink(const std::string &sink) = 0;

    virtual std::unique_ptr<mic_t> microphone(const std::uint8_t *mapping, int channels, std::uint32_t sample_rate, std::uint32_t frame_size) = 0;

    virtual std::optional<sink_t> sink_info() = 0;

    virtual ~audio_control_t() = default;
  };

  void freeInput(void *);

  using input_t = util::safe_ptr<void, freeInput>;

  std::filesystem::path appdata();

  /**
   * Return the active interactive user's writable LocalAppData directory.
   *
   * Unlike appdata(), this remains writable by de-elevated children when Sunshine itself
   * runs as SYSTEM. An empty path means no interactive user profile is available.
   */
  std::filesystem::path user_local_appdata();

  /**
   * Return a stable identifier for the interactive user whose writable data root is
   * returned by user_local_appdata(). On Windows this is the account SID.
   */
  std::optional<std::string> active_user_id();

  /**
   * Execute filesystem work using the active interactive user's token when the host is
   * running as SYSTEM or elevated. An already-standard process executes directly after
   * its account/session identity is matched to the active shell.
   */
  std::error_code run_as_active_user(
    const std::function<void()> &callback,
    const std::optional<std::string> &expected_user_id = std::nullopt
  );

  std::string get_mac_address(const std::string_view &address);

  std::string get_local_ip_for_gateway();

  std::string from_sockaddr(const sockaddr *const);
  std::pair<std::uint16_t, std::string> from_sockaddr_ex(const sockaddr *const);

  std::unique_ptr<audio_control_t> audio_control();

  /**
   * @brief Get the native D3D11 display capture instance.
   * If display_name is empty, use the first monitor that's compatible you can find
   * If you require to use this parameter in a separate thread, make a copy of it.
   * @param display_name The name of the monitor that SHOULD be displayed
   * @param config Stream configuration
   * @param retirement Optional capture-thread ownership-return slot for the selected display.
   * @param denied_desktop What to do when Desktop Duplication is refused during a desktop switch.
   * @return The display_t instance, or nullptr when both DDUP and WGC initialization fail, or
   *         when the open was deferred.
   */
  std::shared_ptr<display_t> display(
    const std::string &display_name,
    const video::config_t &config,
    capture_backend_e preferred_backend = capture_backend_e::ddup,
    std::weak_ptr<capture_display_retirement_t> retirement = {},
    denied_desktop_e denied_desktop = denied_desktop_e::defer
  );

  // A list of names accepted by display().
  std::vector<std::string> display_names();

  /**
   * @brief Check if GPUs/drivers have changed since the last call to this function.
   * @return `true` if a change has occurred or if it is unknown whether a change occurred.
   */
  bool needs_encoder_reenumeration();

  boost::process::v1::child run_command(bool elevated, bool interactive, const std::string &cmd, boost::filesystem::path &working_dir, const boost::process::v1::environment &env, FILE *file, std::error_code &ec, boost::process::v1::group *group);

  /**
   * Launch a process with the active interactive user's standard token.
   *
   * Unlike run_command(false, ...), this never inherits an elevated Sunshine token on
   * Windows. It fails closed when no standard interactive token is available.
   */
  boost::process::v1::child run_command_unelevated(
    bool interactive,
    const std::string &cmd,
    boost::filesystem::path &working_dir,
    const boost::process::v1::environment &env,
    FILE *file,
    std::error_code &ec,
    boost::process::v1::group *group,
    const std::optional<std::string> &expected_user_id = std::nullopt
  );

  enum class thread_priority_e : int {
    low,  ///< Low priority
    normal,  ///< Normal priority
    high,  ///< High priority
    critical  ///< Critical priority
  };
  void adjust_thread_priority(thread_priority_e priority);

  // Share process-wide timer, DWM, and priority setup across local and remote presentation.
  // Hold through capture/presentation teardown; the last owner restores the acquired state.
  [[nodiscard]] std::unique_ptr<deinit_t> acquire_presentation_scheduling();

  // Whether this program's driver profile leaves variable refresh to the driver instead of
  // asking for a fixed refresh rate. A local presenter allows it while it presents to a monitor
  // on a Windows desktop refresh rate, and must set it before creating its graphics device.
  // Returns false when the profile could not be written.
  bool set_presentation_variable_refresh(bool allowed);

  // Refresh any platform workaround needed to keep a remote mouse cursor visible.
  void refresh_mouse_keys();

  // Allow OS-specific actions to be taken to prepare for streaming
  void streaming_will_start();
  void streaming_will_stop();

  void restart();

  inline constexpr size_t MAX_UDP_BATCH_PACKETS = 64;

  // Fixed-size payloads in wire order. Each of the data and parity ranges is contiguous.
  struct udp_payload_block_t {
    char *data;
    char *parity;
    size_t data_count;
    size_t parity_count;
    size_t payload_size;

    [[nodiscard]] size_t size() const {
      return data_count + parity_count;
    }

    [[nodiscard]] char *payload_at(size_t index) const {
      return index < data_count
               ? data + index * payload_size
               : parity + (index - data_count) * payload_size;
    }
  };

  struct batched_send_info_t {
    // Headers start at this batch. Payload indices are relative to the entire FEC block.
    const udp_payload_block_t &payloads;
    const char *headers;
    size_t header_size;
    size_t first_packet;
    size_t packet_count;

    std::uintptr_t native_socket;
    const boost::asio::ip::address &target_address;
    uint16_t target_port;
    const boost::asio::ip::address &source_address;

    [[nodiscard]] const char *header_at(size_t index) const {
      return headers + index * header_size;
    }

    [[nodiscard]] const char *payload_at(size_t index) const {
      return payloads.payload_at(first_packet + index);
    }
  };

  enum class udp_send_status_e {
    sent,
    retry_later,
    retry_individually,
    failed,
  };

  struct udp_send_result_t {
    udp_send_status_e status;
    int native_error;

    [[nodiscard]] static udp_send_result_t from_native_error(int error, size_t packet_count);
  };

  // Both ranges are borrowed only until this synchronous call returns. A busy socket
  // and an unsupported segmentation request require different recovery paths.
  [[nodiscard]] udp_send_result_t try_send_batch(const batched_send_info_t &send_info);

  struct send_info_t {
    const char *header;
    size_t header_size;
    const char *payload;
    size_t payload_size;

    std::uintptr_t native_socket;
    boost::asio::ip::address &target_address;
    uint16_t target_port;
    boost::asio::ip::address &source_address;
  };

  bool send(send_info_t &send_info);

  enum class qos_data_type_e : int {
    audio,  ///< Audio
    video  ///< Video
  };

  /**
   * @brief Enable QoS on the given socket for traffic to the specified destination.
   * @param native_socket The native socket handle.
   * @param address The destination address for traffic sent on this socket.
   * @param port The destination port for traffic sent on this socket.
   * @param data_type The type of traffic sent on this socket.
   * @param dscp_tagging Specifies whether to enable DSCP tagging on outgoing traffic.
   */
  std::unique_ptr<deinit_t> enable_socket_qos(uintptr_t native_socket, boost::asio::ip::address &address, uint16_t port, qos_data_type_e data_type, bool dscp_tagging);

  /**
   * @brief Open a url in the default web browser.
   * @param url The url to open.
   */
  void open_url(const std::string &url);

  /**
   * @brief Attempt to gracefully terminate a process group.
   * @param native_handle The native handle of the process group.
   * @return `true` if termination was successfully requested.
   */
  bool request_process_group_exit(std::uintptr_t native_handle);

  /**
   * @brief Check if a process group still has running children.
   * @param native_handle The native handle of the process group.
   * @return `true` if processes are still running.
   */
  bool process_group_running(std::uintptr_t native_handle);

  input_t input();
  void move_mouse(input_t &input, int deltaX, int deltaY);
  void abs_mouse(input_t &input, const touch_port_t &touch_port, float x, float y);

  void button_mouse(input_t &input, int button, bool release);
  void scroll(input_t &input, int distance);
  void hscroll(input_t &input, int distance);
  void keyboard_update(input_t &input, uint16_t modcode, bool release, uint8_t flags);
  void gamepad_update(input_t &input, int nr, const gamepad_state_t &gamepad_state);
  void unicode(input_t &input, char *utf8, int size);

  typedef deinit_t client_input_t;

  /**
   * @brief Allocate a context to store per-client input data.
   * @param input The global input context.
   * @return A unique pointer to a per-client input data context.
   */
  std::unique_ptr<client_input_t> allocate_client_input_context(input_t &input);

  /**
   * @brief Send a touch event to the OS.
   * @param input The client-specific input context.
   * @param touch_port The current viewport for translating to screen coordinates.
   * @param touch The touch event.
   */
  void touch_update(client_input_t *input, const touch_port_t &touch_port, const touch_input_t &touch);

  /**
   * @brief Send a pen event to the OS.
   * @param input The client-specific input context.
   * @param touch_port The current viewport for translating to screen coordinates.
   * @param pen The pen event.
   */
  void pen_update(client_input_t *input, const touch_port_t &touch_port, const pen_input_t &pen);

  /**
   * @brief Send a gamepad touch event to the OS.
   * @param input The global input context.
   * @param touch The touch event.
   */
  void gamepad_touch(input_t &input, const gamepad_touch_t &touch);

  /**
   * @brief Send a gamepad motion event to the OS.
   * @param input The global input context.
   * @param motion The motion event.
   */
  void gamepad_motion(input_t &input, const gamepad_motion_t &motion);

  /**
   * @brief Send a gamepad battery event to the OS.
   * @param input The global input context.
   * @param battery The battery event.
   */
  void gamepad_battery(input_t &input, const gamepad_battery_t &battery);

  /**
   * @brief Create a new virtual gamepad.
   * @param input The global input context.
   * @param id The gamepad ID.
   * @param metadata Controller metadata from client (empty if none provided).
   * @param feedback_queue The queue for posting messages back to the client.
   * @return 0 on success.
   */
  int alloc_gamepad(input_t &input, const gamepad_id_t &id, const gamepad_arrival_t &metadata, feedback_queue_t feedback_queue);
  void free_gamepad(input_t &input, int nr);

  /**
   * @brief Get the supported platform capabilities to advertise to the client.
   * @return Capability flags.
   */
  platform_caps::caps_t get_capabilities();

#define SERVICE_NAME "Apollo"
#define SERVICE_TYPE "_nvstream._tcp"

  namespace publish {
    [[nodiscard]] std::unique_ptr<deinit_t> start();
  }

  [[nodiscard]] std::unique_ptr<deinit_t> init();

  /**
   * @brief Returns the current computer name in UTF-8.
   * @return Computer name or a placeholder upon failure.
   */
  std::string get_host_name();

  /** The oldest supported Windows: Windows 11 24H2. */
  inline constexpr std::uint32_t minimum_windows_build = 26100;

  /**
   * @brief Returns the running Windows build number, as the system itself reports it.
   * @return Build number, or zero when it cannot be read.
   */
  std::uint32_t windows_build_number();

  /**
   * @brief Gets the supported gamepads for this platform backend.
   * @details This may be called prior to `platf::input()`!
   * @param input Pointer to the platform's `input_t` or `nullptr`.
   * @return Vector of gamepad options and status.
   */
  std::vector<supported_gamepad_t> &supported_gamepads(input_t *input);

  struct high_precision_timer: private boost::noncopyable {
    virtual ~high_precision_timer() = default;

    /**
     * @brief Sleep for the duration
     * @param duration Sleep duration
     */
    virtual void sleep_for(const std::chrono::nanoseconds &duration) = 0;

    /**
     * @brief Check if platform-specific timer backend has been initialized successfully
     * @return `true` on success, `false` on error
     */
    virtual operator bool() = 0;
  };

  /**
   * @brief Create platform-specific timer capable of high-precision sleep
   * @return A unique pointer to timer
   */
  std::unique_ptr<high_precision_timer> create_high_precision_timer();

  /**
   * @brief Create a waiter that ends safe::event_t timed pops at their deadline.
   * @details Windows: a high-resolution waitable timer armed at each wait's deadline and an
   * auto-reset event for the notifications; the waiting thread waits for either itself.
   * @return The waiter, or nullptr when it cannot be created (such pops then end at a scheduler tick).
   */
  std::unique_ptr<safe::deadline_waiter_t> create_deadline_waiter();

  std::string
    get_clipboard();

  bool
    set_clipboard(const std::string &content);

}  // namespace platf
