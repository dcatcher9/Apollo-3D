/**
 * @file globals.h
 * @brief Declarations for globally accessible variables and functions.
 */
#pragma once

// local includes
#include "entry_handler.h"
#include "thread_pool.h"

/**
 * @brief A thread pool for processing tasks.
 */
extern thread_pool_util::ThreadPool task_pool;
// Serialized session and display cleanup can block on process termination.
extern thread_pool_util::ThreadPool lifecycle_pool;
// Deadlines run independently from input and display work.
extern thread_pool_util::ThreadPool watchdog_pool;

// Declare global singleton used for NVIDIA control panel modifications
#include "platform/windows/nvprefs/nvprefs_interface.h"

/**
 * @brief A global singleton used for NVIDIA control panel modifications.
 */
extern nvprefs::nvprefs_interface nvprefs_instance;

/**
 * @brief Handles process-wide communication.
 */
namespace mail {
#define MAIL(x) \
  constexpr auto x = std::string_view { \
    #x \
  }

  /**
   * @brief A process-wide communication mechanism.
   */
  extern safe::mail_t man;

  // Global mail
  MAIL(shutdown);
  MAIL(broadcast_shutdown);
  // Local mail
  MAIL(touch_port);
  MAIL(idr);
  MAIL(invalidate_ref_frames);
  MAIL(gamepad_feedback);
  MAIL(ds5_haptics_feedback);
  MAIL(hdr);
  MAIL(sbs_depth_status);
  MAIL(sbs_telemetry);
  MAIL(game_source_status);
  MAIL(video_mode);
  MAIL(live_video_mode_ack);
  MAIL(stream_gamma);
  MAIL(stream_gamma_ack);
#undef MAIL

}  // namespace mail
