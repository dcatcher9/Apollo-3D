/**
 * @file src/process.h
 * @brief Declarations for the startup and shutdown of the apps started by a streaming Session.
 */
#pragma once

#ifndef __kernel_entry
  #define __kernel_entry
#endif

#ifndef BOOST_PROCESS_VERSION
  #define BOOST_PROCESS_VERSION 1
#endif

// standard includes
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string_view>
#include <thread>
#include <unordered_map>

// lib includes
#include <boost/process/v1/child.hpp>
#include <boost/process/v1/environment.hpp>
#include <boost/process/v1/group.hpp>
#include <boost/process/v1/search_path.hpp>
#include <boost/property_tree/ptree.hpp>

// local includes
#include "config.h"
#include "platform/common.h"
#include "process_display_context.h"
#include "utility.h"

#include "platform/windows/virtual_display_session.h"

namespace platf::primary_display {
  struct retained_display_t;
}

namespace proc {
  enum class refresh_result_e { applied, deferred, failed };
  using file_t = util::safe_ptr_v2<FILE, int, fclose>;

  /** Transport-derived startup values consumed once; the retained display record owns none. */
  struct launch_options_t {
    std::uint32_t launch_session_id;
    bool host_audio;
    int surround_info;
  };

  extern std::atomic<VDISPLAY::DRIVER_STATUS> vDisplayDriverStatus;

  struct hdr_worker_state_t;

  enum class local_ar_handoff_e {
    ready,
    remote_busy,
    cleanup_timeout,
  };

#ifdef SUNSHINE_TESTS
  enum class display_topology_test_operation_e {
    refresh_binding,
    request_hdr,
    promote,
    restore,
    pause,
    wake,
    reactivate,
    retire,
  };

  using display_topology_test_hook_t =
    std::function<bool(display_topology_test_operation_e, bool)>;

  namespace testing {
    /**
     * Native side effects a test can replace. An unset edge keeps the production call, so a test
     * sets only the edges it observes; a display-context fixture sets every one.
     */
    struct native_edges_t {
      std::function<bool()> encoder_probing_allowed;
      std::function<bool()> recover_primary;
      std::function<bool(std::uint64_t, std::chrono::milliseconds, bool)> remote_starting;
      std::function<void(std::uint64_t, std::chrono::milliseconds)> remote_awaiting;
      std::function<void(std::uint64_t)> remote_ended;
      std::function<std::string(const std::string &)> map_display_name;
      std::function<std::vector<std::string>()> capture_display_names;
      std::function<void(bool)> start_hdr_worker;
      VDISPLAY::session_io_t display_io;
      display_topology_test_hook_t topology;
      std::function<std::optional<DEVMODEW>(std::wstring_view)> query_mode;
      std::function<LONG(std::wstring_view, int, int, int, bool)> change_mode;
      std::function<LONG(std::wstring_view, const VDISPLAY::session_mode_record_t &)> record_mode;
      std::function<bool(std::wstring_view)> baseline_active;
      std::function<bool()> settings_unavailable;

      [[nodiscard]] bool replaces_display_io() const noexcept {
        return static_cast<bool>(display_io.create);
      }
    };
  }  // namespace testing

  bool retiredVirtualDisplayRemovalAllowedForTest(
    bool desktopDeactivationRequested,
    bool detachConfirmedReady
  );
  bool virtualDisplayRetirementHandoffMarksSessionForTest(
    bool hasBoundDisplay,
    bool retiringBoundDisplay
  );
  bool explorerRepairAllowedForRetirementForTest(
    bool finalTeardown,
    bool restartEnabled,
    bool activeDesktopRemovalDebt
  );
#endif

  typedef config::prep_cmd_t cmd_t;

  /**
   * pre_cmds -- guaranteed to be executed unless any of the commands fail.
   * detached -- commands detached from Sunshine
   * cmd -- Runs indefinitely until:
   *    No session is running and a different set of commands it to be executed
   *    Command exits
   * working_dir -- the process working directory. This is required for some games to run properly.
   * cmd_output --
   *    empty    -- The output of the commands are appended to the output of sunshine
   *    "null"   -- The output of the commands are discarded
   *    filename -- The output of the commands are appended to filename
   */
  struct ctx_t {
    std::vector<cmd_t> prep_cmds;

    /**
     * Some applications, such as Steam, either exit quickly, or keep running indefinitely.
     *
     * Apps that launch normal child processes and terminate will be handled by the process
     * grouping logic (wait_all). However, apps that launch child processes indirectly or
     * into another process group (such as UWP apps) can only be handled by the auto-detach
     * heuristic which catches processes that exit 0 very quickly, but we won't have proper
     * process tracking for those.
     *
     * For cases where users just want to kick off a background process and never manage the
     * lifetime of that process, they can use detached commands for that.
     */
    std::vector<std::string> detached;

    std::string idx;
    std::string uuid;
    std::string name;
    std::string cmd;
    std::string working_dir;
    std::string output;
    std::string image_path;
    std::string id;
    bool elevated;
    bool auto_detach;
    bool wait_all;
    // Set only on Apollo's generated Virtual Display tile. This deliberately does not restore
    // the retired user-configurable per-app virtual-display switch.
    bool synthetic_virtual_display = false;
    std::chrono::seconds exit_timeout;
  };

  /** Owned metadata for application listings, independent of launch commands and policy. */
  struct app_list_entry_t {
    std::string idx;
    std::string uuid;
    std::string name;
    std::string image_path;
    std::string id;
    bool synthetic_virtual_display = false;
  };

  enum class app_lookup_status_e {
    found,
    not_found,
    identity_mismatch,
  };

  struct app_lookup_result_t {
    app_lookup_status_e status = app_lookup_status_e::not_found;
    std::optional<ctx_t> app;
  };

  struct process_status_t {
    int app_id;
    std::string app_name;
    std::string app_uuid;
    bool virtual_display;
    std::uint64_t host_session_id;
    bool enable_hdr;
    std::string client_uuid;
    bool virtual_display_only;
  };

  struct render_size_t {
    std::uint32_t width;
    std::uint32_t height;

    bool operator==(const render_size_t &) const = default;
  };

  /** Scale a client mode exactly as the production render path does. */
  std::optional<render_size_t> calculate_render_size(
    std::uint32_t client_width,
    std::uint32_t client_height,
    std::uint32_t scale_factor
  );

  /**
   * Outcome of a live (no-reconnect) stream geometry/rate change.
   * The underlying type is fixed so stream.h can declare this opaquely for its 0x3008
   * acknowledgement mapping without including this header.
   */
  enum class live_video_mode_result_e : int {
    applied,  ///< The desktop now presents the requested mode.
    unchanged,  ///< The request repeats the session's requested mode; the display mode was left as is.
    needs_reconnect,  ///< A fresh launch is required; the live desktop may no longer be proven.
    failed,  ///< Attempted and rolled back; the session keeps its previous mode.
  };

  /** A failed apply is retryable only when the previous desktop contract was proven restored. */
  [[nodiscard]] constexpr live_video_mode_result_e live_video_mode_failure_result(
    bool rollback_succeeded
  ) noexcept {
    return rollback_succeeded ?
             live_video_mode_result_e::failed :
             live_video_mode_result_e::needs_reconnect;
  }

  class proc_t {
  public:
    KITTY_DEFAULT_CONSTR_MOVE_THROW(proc_t)

    std::string initial_display;

    proc_t(
      boost::process::v1::environment &&env,
      std::vector<ctx_t> &&apps
    ):
        _env(std::move(env)),
        _apps(std::move(apps)) {
    }

    /** Take ownership of the selected snapshot after cleanup and request validation pass.
     *  display_context must be non-null; validation and cleanup retain their existing order. */
    int execute(
      ctx_t &&app,
      std::shared_ptr<process_display_context_t> display_context,
      launch_options_t launch_options,
      bool probe_encoder);

    /**
     * @return `_app_id` if a process is running, otherwise returns `0`
     */
    int running();

    /** True when the command-backed app ended; does not tear down display/process state.
     * Never waits for the process lock: while another thread holds it the answer is false,
     * and the caller's next poll decides.
     */
    bool stream_process_exited();

    /** Coherent process/session snapshot; never tears down an exited app's active media. */
    process_status_t get_status();

    ~proc_t();

    std::vector<app_list_entry_t> get_app_list() const;
    // Resolve both identifiers against one locked list, copying only the selected entry.
    app_lookup_result_t resolve_app(std::optional<int> app_id, std::string_view app_uuid) const;
    std::string get_app_image(int app_id);
    std::string get_last_run_app_name();
    std::string get_running_app_uuid();
    /** Stable retained process-instance token. Zero means no resumable process exists. */
    std::uint64_t get_host_session_id() const;
    /** Apply a reconnect's render/display/HDR contract without relaunching the application. */
    int reconfigure_retained_session(
      std::shared_ptr<process_display_context_t> display_context,
      std::uint32_t launch_session_id);
    /**
     * Resize the session's virtual desktop in place for a live 0x3007 mode change. The streaming
     * session, its capture pipeline and its RTSP session all survive. Never recreates the monitor:
     * recreation retires it from the Windows topology and would kill the in-flight capture.
     * Edge-triggered: only a width, height or refresh that differs from the session's requested
     * mode changes the display. A repeated request returns `unchanged` without querying or
     * restoring the display mode, so an application-chosen mode such as exclusive fullscreen at
     * another rate stays in place; the client is acknowledged once the encoder rebuilds, and the
     * exact binding is re-resolved and republished when Windows renamed it. After a change that
     * could not prove its outcome, every request returns `needs_reconnect` until a resume.
     * @param width Requested client source width; the display renders it at the session's scale.
     * @param height Requested client source height; the display renders it at the session's scale.
     * @param fps_millihz Requested refresh rate in millihertz, compared at the wire's 0.01 Hz.
     * @param expected_launch_session_id Session identity captured with the control request. A
     * stale worker must never resize a replacement session's desktop.
     */
    live_video_mode_result_e apply_live_video_mode(
      int width,
      int height,
      int fps_millihz,
      std::uint32_t expected_launch_session_id
    );
    /**
     * Hint for the serialized live-mode worker: would `apply_live_video_mode` have
     * real work to do? Only a changed requested mode, an unproven display, or a published capture
     * target that differs from the exact owned binding answers "yes"; the display mode itself is
     * never queried.
     * A bitrate-only change remains ordered behind any active encoder transaction. This never
     * waits on the process lock; a transition already in flight conservatively answers "yes".
     * The Windows identity query runs on that worker, not the input/control thread.
     */
    bool live_video_mode_needs_display_change(int width, int height, int fps_millihz);
    /** Adopt the remote streaming session's virtual-display lease before platform startup. */
    bool activate_remote_virtual_display_lease(std::uint64_t lease);
    /** Restore the original primary on disconnect, retaining apps/display for a warm reconnect. */
    bool restore_primary_display();
    /** Restore an inactive remote session's physical desktop without keeping its VD active. */
    bool pause_display_for_resume();
    void terminate(bool immediate = false, bool needs_refresh = true);

    /** Thread-safe snapshot/update of the display selected by the capture pipeline. */
    std::string get_display_name() const;
    void set_display_name(std::string name);

    /**
     * Release an inactive remote virtual desktop before local AR creates its own source.
     * Active or connecting remote sessions are never terminated. monitor_session only names the
     * local session in the log: a shutter monitor session, or an AR glasses session.
     */
    local_ar_handoff_e prepare_local_ar_handoff(const std::stop_source &construction_stop, bool monitor_session);
    /**
     * Give an orderly host shutdown one final bounded chance to finish deferred monitor removal
     * and the optional Explorer repair before the retirement workers are stopped.
     */
    static bool drain_retired_virtual_display_for_shutdown(
      std::chrono::milliseconds timeout
    );

  private:
    friend refresh_result_e refresh(const std::string &file_name, bool needs_terminate, bool wait_for_display_driver, bool strict);
#ifdef SUNSHINE_TESTS
    friend struct process_test_access;
    friend struct launch_transaction_test_access;
    friend struct process_display_context_test_access;
#endif
    int running_locked();
    bool stream_process_exited_locked();
    void set_display_name_locked(std::string name);

    int _app_id = 0;
    bool _virtual_display = false;
    std::uint64_t _host_session_id = 0;
    // The process token/GUID survive resume; the authorized live-control transport does not.
    std::uint32_t _active_launch_session_id = 0;

    boost::process::v1::environment _env;

    std::shared_ptr<process_display_context_t> _display_context;
    VDISPLAY::session_t _display_session;
    // Adapter notification only: a later failed topology check must not repeat the wake request.
    bool _pause_wake_attempted = false;
    bool _virtual_display_retirement_handed_off = false;
    // Client-owned policy for the active launch or resume.
    bool _virtual_display_only = false;
    // Set while a live mode change that touched the display has not proven its outcome, which told
    // the client to reconnect. Every live request then requires a reconnect until a resume or a new
    // launch proves the display again. It is never inferred from the observed display mode.
    bool _live_display_unproven = false;
#ifdef SUNSHINE_TESTS
    // Process tests replace display, HDR and remote-lease side effects through this one seam
    // while preserving resume/teardown control flow.
    testing::native_edges_t _test_edges;
#endif
    struct session_display_mode_t {
      int width;
      int height;
      int fps_millihz;

      bool operator==(const session_display_mode_t &) const = default;
    };

    // The session mode last saved as the virtual monitor's default mode; empty when unsaved.
    std::optional<session_display_mode_t> _saved_virtual_display_mode;
    std::optional<std::uint64_t> _remote_virtual_display_lease;
    VDISPLAY::session_t create_retained_virtual_display(
      std::uint32_t width,
      std::uint32_t height,
      std::uint32_t fps,
      const GUID &guid,
      const std::optional<LUID> &render_adapter
    );
    bool retire_virtual_display(
      VDISPLAY::session_t &owner,
      std::chrono::milliseconds timeout,
      bool deactivate_desktop,
      bool final_teardown,
      bool restart_explorer_after_removal
    );
    static bool prepare_retired_virtual_display_for_removal(std::chrono::milliseconds timeout);
    static void schedule_retired_virtual_display_cleanup();
    static bool has_retired_virtual_display();
    void clear_virtual_display_binding();
    bool refresh_virtual_display_binding();
    std::optional<DEVMODEW> query_virtual_display_mode();
    /** Test (`probe`) or temporarily apply a mode on the virtual display; never saves topology. */
    LONG configure_virtual_display_mode(const wchar_t *name, int width, int height, int fps_millihz, bool probe);
    /** True while Windows cannot change display settings (locked session or no CCD access). */
    bool display_settings_unavailable();
    /** True while the desktop is still the user's own topology around the bound virtual display. */
    bool virtual_display_baseline_topology_active();
    /**
     * Save the verified session mode as the virtual monitor's default mode, so an application
     * that requests an unspecified fullscreen refresh rate can receive the session rate. Callers
     * save before topology promotion; the save is skipped unless the user's own topology is still
     * active, and is not repeated for an already saved mode. A failure is logged and leaves the
     * temporary session mode in place.
     */
    bool save_virtual_display_session_mode(int width, int height, int fps_millihz);
    bool prepare_retained_display_for_resume();
    bool prepare_retained_display_after_settle();
    bool promote_virtual_display(
      bool enable_hdr,
      std::chrono::milliseconds topology_retry_window = std::chrono::milliseconds::zero()
    );
    void adopt_virtual_display(
      VDISPLAY::session_t created_display,
      bool enable_hdr
    );
    static bool wait_for_retired_virtual_display(
      std::chrono::milliseconds timeout,
      bool wait_for_explorer_repair = true
    );
    void start_hdr_worker(bool enable_hdr);
    bool request_hdr_state(bool enable_hdr, std::chrono::milliseconds timeout);
    void stop_hdr_worker();

    std::shared_ptr<hdr_worker_state_t> _hdr_worker_state;
    std::jthread _hdr_worker;

    std::string display_name;

    std::vector<ctx_t> _apps;
    ctx_t _app {};
    std::chrono::steady_clock::time_point _app_launch_time;

    // If no command associated with _app_id, yet it's still running
    bool placebo {};

    boost::process::v1::child _process;
    boost::process::v1::group _process_group;

    file_t _pipe;
    std::size_t _completed_prep_commands = 0;
  };

  boost::filesystem::path
    find_working_directory(const std::string &cmd, const boost::process::v1::environment &env);

  // wait_for_display_driver retries a not-yet-ready virtual-display driver for a few seconds.
  // During a Web UI save, skip the wait and use strict parsing to retain the old catalog
  // on failure. Startup retains the Desktop fallback for unreadable configuration.
  refresh_result_e refresh(const std::string &file_name, bool needs_terminate = true, bool wait_for_display_driver = true, bool strict = false);

  /**
   * @brief Initialize proc functions
   * @return Unique pointer to `deinit_t` to manage cleanup
   */
  std::unique_ptr<platf::deinit_t> init();

  /**
   * @brief Terminates all child processes in a process group.
   * @param proc The child process itself.
   * @param group The group of all children in the process tree.
   * @param exit_timeout The timeout to wait for the process group to gracefully exit.
   */
  void terminate_process_group(boost::process::v1::child &proc, boost::process::v1::group &group, std::chrono::seconds exit_timeout);

  extern proc_t proc;

}  // namespace proc

#ifdef BOOST_PROCESS_VERSION
  #undef BOOST_PROCESS_VERSION
#endif
