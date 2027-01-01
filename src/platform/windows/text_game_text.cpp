/**
 * @file src/platform/windows/text_game_text.cpp
 * @brief What the Host AI path observes of a Game 3D text game and its helper: the game in
 *        front, and the text mask its helper gives.
 */
#include "text_game_text.h"

#include "game3d_win32_util.h"
#include "reshade_bridge.h"

// standard includes
#include <algorithm>
#include <cmath>
#include <utility>

// platform includes
#include <windows.h>

// local includes
#include "src/logging.h"

namespace platf::dxgi {
  using namespace std::literals;

  namespace {
    /** When the process with this id was created, or zero when it cannot be opened. */
    std::uint64_t process_creation_time(const std::uint32_t process_id) {
      return platf::game3d::win32::process_id_creation_time(process_id);
    }
  }  // namespace

  std::optional<text_game_text_t::identity_t> text_game_text_t::observe(
    const time_point_t now,
    const foreground_window::rect_t &screen
  ) {
    // Capture the identity before observe() clears its previous source. Keep
    // checking process creation time and conversion permission on every poll.
    return observe(now, screen, [this, target = picture_target(), screen] {
      const auto picture = foreground_window::sample_picture_root(target.window ? target : obscured_game_, screen);
      obscured_game_ = picture.obscured;
      return picture.root;
    }, process_creation_time);
  }

  std::optional<text_game_text_t::identity_t> text_game_text_t::observe(
    const time_point_t now,
    const foreground_window::rect_t &screen,
    const std::function<foreground_window::observation_t()> &sample_foreground,
    const std::function<std::uint64_t(std::uint32_t)> &creation_time_of
  ) {
    if (checked_at_ != time_point_t {} && now - checked_at_ < 250ms) {
      return source_;
    }
    checked_at_ = now;
    const auto previous = std::exchange(source_, std::nullopt);
    const auto foreground = sample_foreground();
    const auto &client = foreground.client_screen_rect;
    // While its window is dragged or resized, and for a sample that could not be completed,
    // the game is still the one in front: only where its picture lies is unknown. It stays
    // converted and its text is left unprotected, instead of the session dropping to flat eyes
    // and reporting the game gone for the length of a drag.
    const bool geometry_pending = foreground.status == foreground_window::status_e::interactive_move_size ||
                                  foreground.status == foreground_window::status_e::geometry_unavailable ||
                                  foreground.status == foreground_window::status_e::foreground_changed;
    if (geometry_pending && previous && foreground.process_id == previous->process_id) {
      client_ = {};
      source_ = previous;
      return source_;
    }
    std::uint64_t creation_time = 0u;
    // Its picture is on this display, or reaches past it by no more than the Host path's own
    // window region allows.
    if (foreground_window::carries_geometry(foreground.status) && foreground.process_id &&
        foreground_window::visible_on_output(client, screen).valid()) {
      creation_time = creation_time_of(foreground.process_id);
    }
    // The list decides, for this very process. A helper adds the game's own text where it runs;
    // a game without one is converted all the same.
    if (creation_time == 0u || !platf::game3d::text_hook::converted(foreground.process_id, creation_time)) {
      // The reader's own handles would keep an exited game's sections alive.
      reader_.close();
      coverage_uploaded_ = false;
      helper_loaded_ = false;
      return std::nullopt;
    }
    // The whole picture, also where it reaches past the display: the helper's surface is that
    // whole picture, and give_text() places its rows by this rectangle.
    client_ = {client.left - screen.left, client.top - screen.top, client.right - screen.left, client.bottom - screen.top};
    window_ = foreground.window;
    window_client_ = client;
    other_window_.reset();
    const identity_t identity {foreground.process_id, creation_time, 0u};
    if (!helper_identity_ || *helper_identity_ != identity) {
      // Nothing learned about one game, or still on its way back from the GPU, is another's.
      helper_identity_ = identity;
      protected_seen_ = false;
      observations_fresh_ = true;
      usable_ = true;
      given_ = false;
      unprotected_ = {};
      protection_ = {};
      coverage_uploaded_ = false;
      seen_report_ = submitted_report_ = 0u;
      rows_ = {};
    }
    // A helper is loaded when the owner approves the game and again at every start of it, so
    // this can change while the game stays in front.
    helper_loaded_ = platf::game3d::text_hook::loaded(identity.process_id, identity.creation_time);
    if (!helper_loaded_) {
      unprotected_ = platf::game3d::text_hook::unprotected_e::no_helper;
    }
    source_ = identity;
    return source_;
  }

  void text_game_text_t::restart_session() {
    source_.reset();
    obscured_game_ = {};
    checked_at_ = {};
    route_ = route_e::none;
  }

  bool text_game_text_t::switch_route(const bool text_game) {
    const auto route = text_game ? route_e::host : route_e::external_or_flat;
    if (route == route_) {
      return false;
    }
    route_ = route;
    return true;
  }

  bool text_game_text_t::shows_picture_in_front(const std::uint64_t window) {
    // Window handles are 32 bits in either process.
    if (window == 0u || static_cast<std::uint32_t>(window) == static_cast<std::uint32_t>(window_)) {
      return true;
    }
    if (!other_window_ || other_window_->first != window) {
      // The rule an add-on game's child window is taken by, and for the same reason: where the
      // child covers a part only, its picture is not the one laid over the whole client.
      namespace owner = ::reshade_bridge::window_owner;
      const auto verdict = owner::classify(
        platf::reshade_bridge::query_window_physical(window),
        window_,
        source_->process_id,
        {window_client_.left, window_client_.top, window_client_.right, window_client_.bottom}
      );
      other_window_.emplace(window, verdict == owner::verdict::owner);
    }
    return other_window_->second;
  }

  bool text_game_text_t::take_text(const bool answered, const platf::game3d::text_hook::text_t &text) {
    namespace hook = platf::game3d::text_hook;
    // A helper that knows its window reports for that one only. A dialog of the game that lies
    // on its picture leaves the game's window the one in front; one that reaches past it, or
    // another window of the game, is in front itself and is not the picture the text was drawn
    // on.
    if (!answered || text.unsure || text.top >= text.bottom || !shows_picture_in_front(text.window)) {
      unprotected_ = !answered ? hook::unprotected_e::no_helper : text.unsure ? hook::unprotected_e::unsure :
                                                                         hook::unprotected_e::no_text;
      if (answered && text.unsure) {
        // The helper itself says that what it follows may not be text: the card is told at once,
        // and what was submitted while it was trusted no longer speaks for the text.
        protected_seen_ = false;
        observations_fresh_ = true;
      }
      return false;
    }
    return true;
  }

  std::optional<models::given_text_mask_t> text_game_text_t::give_text(
    ID3D11Device *device,
    ID3D11DeviceContext *context,
    const D3D11_TEXTURE2D_DESC &captured,
    const float sdr_white,
    const time_point_t now
  ) {
    namespace hook = platf::game3d::text_hook;
    const auto &client = client_;
    // Any refusal from here on that names no reason of its own is the host's.
    unprotected_ = hook::unprotected_e::unavailable;
    // The game's picture lies on the source, or reaches past it as far as observe() admits. The
    // rectangle is never cut to the source: the helper's surface maps onto the whole of it.
    const foreground_window::rect_t source_rect {0, 0, static_cast<std::int32_t>(captured.Width), static_cast<std::int32_t>(captured.Height)};
    const auto on_source = foreground_window::visible_on_output(client, source_rect);
    if (!source_ || !on_source.valid()) {
      return std::nullopt;
    }
    hook::text_t text;
    const bool answered = reader_.read(source_->process_id, source_->creation_time, text);
    if (!take_text(answered, text)) {
      return std::nullopt;
    }
    D3D11_TEXTURE2D_DESC current {};
    if (coverage_texture_) {
      coverage_texture_->GetDesc(&current);
    }
    if (!coverage_srv_ || current.Width != text.surface_width || current.Height != text.surface_height) {
      coverage_srv_.reset();
      coverage_texture_.reset();
      coverage_uploaded_ = false;
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = text.surface_width;
      desc.Height = text.surface_height;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
      desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &coverage_texture_)) ||
          FAILED(device->CreateShaderResourceView(coverage_texture_.get(), nullptr, &coverage_srv_))) {
        coverage_srv_.reset();
        coverage_texture_.reset();
        return std::nullopt;
      }
    }
    if (!coverage_uploaded_ || coverage_sequence_ != text.sequence) {
      // Only the rows with text are read from the game and only those rows are consulted below.
      const D3D11_BOX rows {0u, text.top, 0u, text.surface_width, text.bottom, 1u};
      const UINT pitch = text.surface_width * 4u;
      context->UpdateSubresource(coverage_texture_.get(), 0u, &rows, text.pixels + static_cast<std::size_t>(text.top) * pitch, pitch, 0u);
      // The game may have drawn meanwhile. Those pixels are then a mix of two moments: usable
      // for this frame, and read again for the next one.
      coverage_uploaded_ = true;
      coverage_sequence_ = reader_.still_current(text) ? text.sequence : text.sequence - 1u;
    }
    const float scale_y = static_cast<float>(client.bottom - client.top) / static_cast<float>(text.surface_height);
    // The coverage picture was read for the surface rows [top, bottom) only, and a source row
    // samples the two surface rows around its centre. The source rows kept are those whose
    // sample lies wholly inside the rows that were read, at any scale of the picture.
    const float text_first = std::ceil(static_cast<float>(client.top) + (static_cast<float>(text.top) + 0.5f) * scale_y - 0.5f);
    const float text_end = std::ceil(static_cast<float>(client.top) + (static_cast<float>(text.bottom) - 0.5f) * scale_y - 0.5f);
    // Text on rows of the picture that are past the source is not protected.
    if (!(text_end > text_first) || text_first < 0.0f || text_end > static_cast<float>(captured.Height)) {
      return std::nullopt;
    }
    // The mask covers the rows of the text and no others: there is no band around them. The
    // rows are only counted in steps of 16, so that a line more or less does not make new planes.
    const auto first = static_cast<LONG>(text_first);
    const auto last = static_cast<LONG>(text_end);
    UINT rows_top = static_cast<UINT>(std::clamp<LONG>(first, on_source.top, on_source.bottom)) / 16u * 16u;
    UINT rows_end = std::min<UINT>(captured.Height, (static_cast<UINT>(std::clamp<LONG>(last, on_source.top, on_source.bottom)) + 15u) / 16u * 16u);
    if (rows_top >= rows_end) {
      return std::nullopt;
    }
    // The rows grow while the game's picture stays where it is: one, two and three lines of
    // dialogue then share one set of planes instead of reallocating them line by line. Rows
    // more than twice what the text has needed for some seconds, as a page of text or a menu
    // leaves behind, are given up, so that one such page does not cost every later frame.
    if (rows_.client == client && rows_.width == captured.Width && rows_.height == captured.Height) {
      const bool oversized = (rows_end - rows_top) * 2u < rows_.end - rows_.top;
      if (!oversized) {
        rows_needed_at_ = now;
      }
      if (!oversized || now - rows_needed_at_ < std::chrono::seconds(3)) {
        rows_top = std::min(rows_top, rows_.top);
        rows_end = std::max(rows_end, rows_.end);
      }
    } else {
      rows_needed_at_ = now;
    }
    rows_ = {client, captured.Width, captured.Height, rows_top, rows_end};
    return models::given_text_mask_t {
      .coverage = coverage_srv_.get(),
      .rect = {
        static_cast<float>(client.left),
        static_cast<float>(client.top),
        1.0f / static_cast<float>(client.right - client.left),
        1.0f / static_cast<float>(client.bottom - client.top),
      },
      .top = rows_top,
      .rows = rows_end - rows_top,
      .text_first = static_cast<std::uint32_t>(text_first),
      .text_end = static_cast<std::uint32_t>(text_end),
      .sdr_white = sdr_white,
    };
  }

  bool text_game_text_t::text_changed() {
    // While the helper is publishing, read() answers with its last complete report.
    platf::game3d::text_hook::text_t text;
    if (source_ && helper_loaded_ && reader_.read(source_->process_id, source_->creation_time, text)) {
      seen_report_ = text.sequence;
    }
    return seen_report_ != submitted_report_;
  }

  void text_game_text_t::note_submission(const std::uint64_t frame_id, const bool usable, const bool given, const bool diagnostics) {
    if (!source_) {
      return;
    }
    if (std::exchange(observations_fresh_, false)) {
      observations_from_ = frame_id;
    }
    usable_ = usable;
    given_ = given;
    if (diagnostics) {
      ++(given ? frames_given_ : frames_without_);
    }
  }

  void text_game_text_t::note_observation(const std::uint64_t frame_id, const bool text_protected, const time_point_t now) {
    if (!source_ || observations_fresh_ || frame_id < observations_from_) {
      return;
    }
    if (text_protected) {
      protected_seen_ = true;
      unprotected_since_.reset();
      ++observations_protected_;
    } else {
      if (!unprotected_since_) {
        unprotected_since_ = now;
      }
      unprotected_at_ = now;
      ++observations_unprotected_;
    }
  }

  bool text_game_text_t::recently_protected() const {
    return protected_seen_ && (!unprotected_since_ || *unprotected_at_ - *unprotected_since_ <= std::chrono::seconds(3));
  }

  void text_game_text_t::report(const time_point_t now, const bool diagnostics) {
    namespace hook = platf::game3d::text_hook;
    if (!source_) {
      return;
    }
    const bool helper = recently_protected();
    const hook::protection_t state {
      helper ? hook::protection_e::game_text : hook::protection_e::none,
      helper ? hook::unprotected_e::none : !usable_ ? hook::unprotected_e::unavailable :
                                      given_      ? hook::unprotected_e::not_shown :
                                                    unprotected_,
    };
    // Told at once when it changes, which a change of the game in front makes it do.
    if (state != protection_ || now - protection_at_ >= std::chrono::seconds(1)) {
      protection_ = state;
      protection_at_ = now;
      hook::report_protection(source_->process_id, source_->creation_time, state);
    }
    if (diagnostics && now - logged_at_ >= std::chrono::seconds(5)) {
      logged_at_ = now;
      BOOST_LOG(info) << "Game 3D text: frames with the helper's text="sv << frames_given_ << " without="sv << frames_without_
                      << " observations with confirmed ink="sv << observations_protected_ << " without confirmed ink="sv << observations_unprotected_
                      << " rows="sv << rows_.top << '+' << (rows_.end - rows_.top)
                      << " separated_draws=" << separated_draws_ << " ordinary_draws=" << ordinary_draws_;
      separated_draws_ = ordinary_draws_ = 0;
      frames_given_ = frames_without_ = observations_protected_ = observations_unprotected_ = 0u;
    }
  }

  void text_game_text_t::reset() {
    reader_.close();
    protected_seen_ = false;
    observations_fresh_ = true;
    helper_identity_.reset();
    helper_loaded_ = false;
    rows_ = {};
    coverage_srv_.reset();
    coverage_texture_.reset();
    coverage_uploaded_ = false;
  }
}  // namespace platf::dxgi
