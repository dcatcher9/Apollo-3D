/**
 * @file src/platform/windows/text_game_text.h
 * @brief What the Host AI path observes of a Game 3D text game and its helper: the game in
 *        front, and the text mask its helper gives.
 */
#pragma once

// standard includes
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

// platform includes
#include <d3d11.h>

// local includes
#include "display.h"
#include "foreground_window_region.h"
#include "game3d_text_hook.h"
#include "src/game_source_tracker.h"
#include "src/video_depth_estimator.h"

namespace platf::dxgi {
  /**
   * The text of one converter's text game.
   *
   * A Game 3D text game has no depth and publishes no stereo of its own. It supplies where its
   * text is, through the text helper loaded into it, and the host supplies the rest: while such
   * a game is in front, packed Game 3D converts the captured picture with the Host AI path.
   *
   * The helper's text is that path's text mask for the frame, in place of the mask network's.
   * Both masks feed Host 3D's group planes and ordinary scene draw. This controller owns
   * the converted game in front, the packed route,
   * the helper's text on this device, and where it lies in the captured picture.
   *
   * A program without 3D of its own takes the same route. It has no helper; to the text chain it
   * is an application like any other.
   */
  class text_game_text_t {
  public:
    using identity_t = ::video::game_source_identity_t;
    using time_point_t = std::chrono::steady_clock::time_point;

    /**
     * The program in front on this display that the host converts, as a game source identity: one
     * on the setup worker's list (game3d_text_hook.h, converted), a text game its owner approved
     * or a program that shows no 3D of its own. The foreground is sampled a few times a second;
     * the stream converts at up to its frame rate. The game is in front also while a dialog of its
     * own lies on its picture, and while its picture reaches slightly past this display
     * (foreground_window::sample_picture_root, foreground_window::visible_on_output).
     *
     * @param screen Where this display is on the Windows desktop.
     */
    std::optional<identity_t> observe(time_point_t now, const foreground_window::rect_t &screen);

    /** observe(), with the foreground sample and a process's creation time supplied. */
    std::optional<identity_t> observe(
      time_point_t now,
      const foreground_window::rect_t &screen,
      const std::function<foreground_window::observation_t()> &sample_foreground,
      const std::function<std::uint64_t(std::uint32_t)> &creation_time
    );

    /** A new session: no game is known to be in front, and no packed route is taken yet. */
    void restart_session();

    /**
     * Take the packed route of this frame: the Host AI path for a text game, or the export or flat
     * path. True when it differs from the route of the previous frame, and the converter then
     * resets what one route must never reuse from the other.
     */
    bool switch_route(bool text_game);

    [[nodiscard]] bool uses_host_depth() const noexcept {
      return route_ == route_e::host;
    }

    // A converted game can own the picture even when it has no text helper.
    [[nodiscard]] foreground_window::picture_target_t picture_target() const noexcept {
      return source_ ? foreground_window::picture_target_t {window_, source_->process_id} :
                       foreground_window::picture_target_t {};
    }

    /**
     * The window in front and the process of a game whose helper is loaded, or zero: what names
     * the context its text is given in. A text game without a helper has no such context; to
     * the text chain it is an application like any other.
     */
    [[nodiscard]] std::uint64_t window() const noexcept {
      return source_ && helper_loaded_ ? static_cast<std::uint64_t>(window_) : 0u;
    }

    [[nodiscard]] std::uint32_t process_id() const noexcept {
      return source_ && helper_loaded_ ? source_->process_id : 0u;
    }

    /**
     * Bring the text the game's helper reports onto this device and say where it lies in the
     * captured picture about to be analysed. Empty, changing nothing, whenever there is no
     * text or any part of it cannot be trusted; the frame then has no text mask.
     *
     * @param captured The captured picture about to be analysed.
     * @param sdr_white What SDR white is in an HDR capture, in scRGB units.
     * @param now When the frame is submitted; it ages the rows the mask keeps.
     */
    std::optional<models::given_text_mask_t> give_text(
      ID3D11Device *device,
      ID3D11DeviceContext *context,
      const D3D11_TEXTURE2D_DESC &captured,
      float sdr_white,
      time_point_t now
    );

    /**
     * Whether the helper has reported since the last submitted frame. A report can come after
     * the picture it belongs to, and a picture that stands still is submitted once more for it.
     * Asked before give_text(), so that a report between the two is not missed.
     */
    [[nodiscard]] bool text_changed();

    /**
     * A frame was submitted. The report text_changed() last saw is that frame's, also where it
     * gave the frame no text: such a report does not make a still picture due again.
     */
    void note_text_submitted() noexcept {
      submitted_report_ = seen_report_;
    }

    void note_layers(bool separated) {
      ++(separated ? separated_draws_ : ordinary_draws_);
    }

    /** The rows the mask covers for this picture so far: the first row and how many. */
    [[nodiscard]] std::array<UINT, 2u> rows() const noexcept {
      return {rows_.top, rows_.end - rows_.top};
    }

    /**
     * A frame of this game is submitted for analysis.
     *
     * @param frame_id The frame's id; the answers of earlier frames are told by theirs.
     * @param usable The Host path can take a given mask, and took this frame's if one was given.
     * @param given This frame's text was given to it.
     * @param diagnostics Count the frame for the log.
     */
    void note_submission(std::uint64_t frame_id, bool usable, bool given, bool diagnostics);

    /**
     * The completed observation of a submitted frame: whether the picture showed text of the
     * helper's and it is protected. That is the GPU's answer for the frame, read back a frame
     * or two late and never waited for; it only informs the setup card and the log. The answer
     * of a frame submitted for another game, or before the helper was last trusted, is ignored.
     */
    void note_observation(std::uint64_t frame_id, bool text_protected, time_point_t now);

    /**
     * Tell the setup card what protects the text of the game in front. Called every conversion,
     * also of a still picture: the card forgets what it is not told again.
     *
     * @param diagnostics Log the counted frames every five seconds.
     */
    void report(time_point_t now, bool diagnostics);

    /** Release the device objects and forget everything learned about the helper. */
    void reset();

  private:
    enum class route_e : std::uint8_t {
      none,
      host,  ///< Host AI path for a text game.
      external_or_flat,  ///< An add-on export, or duplicate flat eyes without one.
    };

    /** The rows a mask covers, and the picture and source they were counted for. */
    struct mask_rows_t {
      foreground_window::rect_t client {};
      UINT width = 0u, height = 0u;
      UINT top = 0u, end = 0u;
    };

    /** The helper's answer for a frame. False, with the reason kept, when there is no usable text. */
    bool take_text(bool answered, const platf::game3d::text_hook::text_t &text);

    /**
     * Whether the picture in the window the helper names is the picture in front: the game's
     * window there, or a child of it that is all the window shows. Zero, a helper that cannot
     * tell its window, reports for the one in front.
     */
    [[nodiscard]] bool shows_picture_in_front(std::uint64_t window);

    /**
     * An observation found the helper's text protected, and the observations since have not
     * found it for more than three seconds: a line that fades or a pause between two lines does
     * not make the card say the text is unprotected. The time runs from the first observation
     * that did not find it to the latest, so a picture that merely stands still says nothing
     * against the text.
     */
    [[nodiscard]] bool recently_protected() const;

    std::optional<identity_t> source_;
    foreground_window::picture_target_t obscured_game_ {};
    time_point_t checked_at_ {};
    route_e route_ = route_e::none;
    // Where the text game's picture is in the captured source, and the text its helper reports.
    // The rectangle is empty while the game is in front but its place is not known. It is the
    // whole picture: it may reach slightly past the source and is never cut to it.
    foreground_window::rect_t client_ {};
    std::uintptr_t window_ = 0u;  ///< The game's window in front.
    foreground_window::rect_t window_client_ {};  ///< Its client area on the desktop.
    /// Another window the helper named, and shows_picture_in_front() of it: asked once for each
    /// sample of the foreground.
    std::optional<std::pair<std::uint64_t, bool>> other_window_;
    mask_rows_t rows_;  ///< The rows the mask has covered so far for this picture.
    time_point_t rows_needed_at_ {};  ///< When the text last needed half of them.
    bool protected_seen_ = false;  ///< An observation found the text protected.
    // The first and the latest observation since that did not find it.
    std::optional<time_point_t> unprotected_since_, unprotected_at_;
    // Observations count from the first frame submitted after the game in front changed or its
    // helper was last distrusted: an answer still on its way back from the GPU is not this text's.
    std::uint64_t observations_from_ = 0u;
    bool observations_fresh_ = true;
    bool usable_ = true;  ///< As the last submitted frame found the Host path.
    bool given_ = false;  ///< The last submitted frame's text was given.
    platf::game3d::text_hook::unprotected_e unprotected_ {};  ///< Why the helper's text was not given, last time.
    platf::game3d::text_hook::protection_t protection_ {};  ///< As last told to the setup card.
    time_point_t protection_at_ {};
    std::optional<identity_t> helper_identity_;
    bool helper_loaded_ = false;  ///< The helper's own record exists in the game in front.
    platf::game3d::text_hook::reader_t reader_;
    texture2d_t coverage_texture_;
    unsigned separated_draws_ = 0, ordinary_draws_ = 0;
    shader_res_t coverage_srv_;
    std::uint32_t coverage_sequence_ = 0u;
    bool coverage_uploaded_ = false;
    std::uint32_t seen_report_ = 0u, submitted_report_ = 0u;  ///< The helper's sequence; see text_changed().
    time_point_t logged_at_ {};
    unsigned frames_given_ = 0u;
    unsigned frames_without_ = 0u;
    unsigned observations_protected_ = 0u;
    unsigned observations_unprotected_ = 0u;
  };
}  // namespace platf::dxgi
