/**
 * @file src/system_tray.h
 * @brief Declarations for the system tray icon and notification system.
 */
#pragma once

/**
 * @brief Handles the system tray icon and notification system.
 */
namespace system_tray {
  /**
   * @brief Callback for opening the UI from the system tray.
   * @param item The tray menu item.
   */
  void tray_open_ui_cb([[maybe_unused]] struct tray_menu *item);

  void tray_force_stop_cb(struct tray_menu *item);

  /**
   * @brief Callback for restarting Sunshine from the system tray.
   * @param item The tray menu item.
   */
  void tray_restart_cb([[maybe_unused]] struct tray_menu *item);

  /**
   * @brief Callback for exiting Sunshine from the system tray.
   * @param item The tray menu item.
   */
  void tray_quit_cb([[maybe_unused]] struct tray_menu *item);

  /**
   * @brief Initializes the system tray without starting a loop.
   * @return 0 if initialization was successful, non-zero otherwise.
   */
  int init_tray();

  /**
   * @brief Processes a single tray event iteration.
   * @return 0 if processing was successful, non-zero otherwise.
   */
  int process_tray_events();

  /**
   * @brief Exit the system tray.
   * @return 0 after exiting the system tray.
   */
  int end_tray();

  /**
   * @brief Sets the tray icon in playing mode and spawns the appropriate notification
   * @param app_name The started application name
   */
  void update_tray_playing(std::string app_name);

  /**
   * @brief Sets the tray icon in stopped mode (app and stream stopped) and spawns the appropriate notification
   * @param app_name The started application name
   */
  void update_tray_stopped(std::string app_name);

  void
    update_tray_launch_error(std::string app_name, int exit_code);

  /**
   * @brief Spawns a notification for PIN Pairing. Clicking it opens the PIN Web UI Page
   */
  void update_tray_require_pin();

  /** Notify the user that a newly seen monitor needs an AR-display decision. */
  bool update_tray_ar_display_decision(std::string display_name);

  /** Notify the user about setup for a detected Game 3D application. */
  bool update_tray_game3d_setup(std::string game_name, std::string detail);

  void update_tray_paired(std::string device_name);

  void update_tray_client_connected(std::string client_name);

  /**
   * @brief Tells the user, once, that something works in a reduced way for this session.
   * @param title Short notification title.
   * @param text One sentence saying what is reduced and why.
   * @return True when the notification was shown.
   */
  bool update_tray_notice(std::string title, std::string text);
  /**
   * @brief Initializes and runs the system tray in a separate thread.
   * @return 0 if initialization was successful, non-zero otherwise.
   */
  int init_tray_threaded();

  /**
   * @brief Stops the threaded system tray and waits for the thread to finish.
   * @return 0 after stopping the threaded tray.
   */
  int end_tray_threaded();
  void drain_stop_requests();
}  // namespace system_tray
