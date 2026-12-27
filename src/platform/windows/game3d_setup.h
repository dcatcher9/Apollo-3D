// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "game3d_detection.h"
#include "game3d_installation.h"
#include "game3d_text_hook.h"
#include "src/reshade_bridge_protocol.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <windows.h>

namespace platf::game3d {
  // A live presentation owns a watch. Process discovery and all disk work run on a
  // separate worker; retiring an encoder never waits for an add-on file operation.
  [[nodiscard]] std::shared_ptr<void> watch_game_setup(RECT capture_rect);

  // What the Game 3D setup card shows. The Web UI's setup routes serialize it.
  struct setup_status_t {
    // The game the card shows: the most recently detected one, retained so that opening the
    // browser does not discard the setup instructions.
    struct card_t {
      std::string game_name;
      std::string executable;  ///< UTF-8. A choice must name exactly this path.
      game_kind_e kind {};
      bool text_helper {};
      bool chosen {};
      bool native {};  ///< 64-bit: the add-on can be installed for a text game by hand as well.
      std::string state;  ///< detail::published_state_name of the outcome shown.
      std::string detail;
      bool reshade_present {};
      std::string reshade_version;  ///< Of the ReShade in the game's folder; empty when unknown.
      bool reshade_outdated {};  ///< It is older than the one Sunshine installs.
      std::string install_script;  ///< UTF-8 path of the bundled add-on installer.
      std::string runtime_install_script;  ///< UTF-8 path of the bundled ReShade installer.
      std::optional<std::string> identity;  ///< Only while the card shows an offer to answer.
    };

    // How the card's text game keeps its text readable, as the capture path found it lately.
    struct text_protection_t {
      text_hook::protection_e protection {};
      std::string detail;  ///< text_hook::describe of that state.
    };

    // An application lately in front on the streamed display that the owner may choose.
    struct choosable_t {
      std::string game_name;
      std::string executable;  ///< UTF-8, as a choice names it.
      std::string identity;
      bool text_helper {};
    };

    std::optional<card_t> card;  ///< Empty until a game was detected.
    bool active {};  ///< A live presentation is watching for games.
    std::optional<text_protection_t> text_protection;  ///< Only while the card's text game is converted.
    std::vector<choosable_t> choosable;  ///< Still running, and not the text game the card shows.
  };

  // Read-only, authenticated Web UI status.
  [[nodiscard]] setup_status_t setup_status();

  // Authenticated Web UI choice for the executable the status currently offers: "install"
  // or "never". The executable path and identity must match that offer exactly. The choice
  // persists across host restarts; installation itself runs on the setup worker.
  // "convert" is the owner's own choice of an application no rule offers: one of those the
  // status lists as lately in front on the streamed display, named by the path and identity
  // listed. It is converted as a text game from then on, at every start, until it is stopped.
  // Returns an error message when the offer no longer matches or the choice cannot be saved.
  [[nodiscard]] std::optional<std::string> decide_setup(std::string_view executable, std::string_view identity, std::string_view decision);

  // At the host's start: the setup worker brings the add-on of every closed game known to have
  // one to this host's version, so that a game's first session after a host update runs the
  // matching add-on. Returns at once.
  void update_installed_games();

  // Join before the host's logging and tray services stop. Pending updates survive
  // mode switches/disconnects within this host process, but never host shutdown.
  void shutdown_setup();

  namespace detail {
    enum class setup_decision_e {
      none,
      install,
      never,
    };

    // What the user confirms for an add-on installation: the executable's file, marked as an
    // installation. A text game's conversion is confirmed by file_identity alone. The rules can
    // take one executable for a text game at one time and for an add-on game at another, and
    // leave to convert its picture is none to write into its folder. Empty on failure.
    [[nodiscard]] std::string installation_identity(const std::filesystem::path &executable);

    // The user's explicit per-executable choices, in one JSON file in the host's config
    // directory. "never" applies to the executable path; "install" applies only while the
    // identity matches the one confirmed. An unreadable file holds no
    // choices, so it can only cause a new offer, never a write. It is read again on the next
    // use, and the next choice saved first moves it aside (game3d_setup.json.bad-<time>)
    // instead of replacing it; when it cannot be moved, that choice is not saved.
    // An "install" may carry the mark that the owner chose the executable where no rule offered
    // it. That mark is what makes the host take the application for a text game at all, so it
    // follows the executable path alone: after a game update the application is still found,
    // and the changed file is offered for confirmation like any other.
    class setup_decisions {
    public:
      explicit setup_decisions(std::filesystem::path file);

      [[nodiscard]] setup_decision_e lookup(const std::filesystem::path &executable, std::string_view identity);
      // True for an executable its owner chose for conversion and has not stopped since.
      [[nodiscard]] bool chosen(const std::filesystem::path &executable);
      // none removes the executable's choice. False when the file cannot be written.
      [[nodiscard]] bool record(const std::filesystem::path &executable, std::string_view identity, setup_decision_e decision, bool chosen = false, std::string *error_out = nullptr);

      // The executables seen with the Sunshine add-on installed. The file keeps them beside the
      // choices for the host's next start; none of them is a choice, so an unreadable file is
      // left as it is for one.
      [[nodiscard]] std::vector<std::filesystem::path> installations();
      void remember_installation(const std::filesystem::path &executable);

    private:
      struct entry_t {
        std::filesystem::path executable;
        std::string identity;
        setup_decision_e decision {};
        bool chosen {};
      };

      void load_locked();
      [[nodiscard]] bool set_aside_locked();
      [[nodiscard]] bool save_locked(const std::vector<entry_t> &entries, const std::vector<std::filesystem::path> &installations, std::string *error_out) const;

      std::mutex mutex_;
      std::filesystem::path file_;
      bool loaded_ {};
      bool unreadable_ {};
      std::vector<entry_t> entries_;
      std::vector<std::filesystem::path> installations_;
    };

    // The applications an owner may choose for conversion: those lately in front on the
    // streamed display that no rule offers. One entry per executable, the latest first, and no
    // more than `most`: a list to pick a game from, not a history. Not thread-safe.
    class choosable_applications {
    public:
      static constexpr std::size_t most = 4;

      struct entry_t {
        detected_game game;  ///< As it is once chosen.
        std::string executable;  ///< The path as the status lists it.
        std::string identity;  ///< Of the executable's file when it was last in front.
      };

      // An application is in front. One whose file cannot be identified is not listed.
      void observe(const detected_game &game, std::string executable, std::string identity);
      void forget(const std::filesystem::path &executable);
      void keep_if(const std::function<bool(const detected_game &game)> &keep);
      // The entry listed under exactly this path and identity.
      [[nodiscard]] std::optional<entry_t> find(std::string_view executable, std::string_view identity) const;

      [[nodiscard]] const std::vector<entry_t> &entries() const {
        return entries_;
      }

    private:
      std::vector<entry_t> entries_;
    };

    // What the setup card shows for a game: the installation's own state, the user's open
    // choice about it, a confirmed installation in progress, or a text game's own state. A text
    // game installs nothing: it shares only the refusals (anti_cheat, unavailable) with the
    // installation states.
    enum class published_state_e {
      installation,  ///< The installation state, published under its own name.
      ready_to_install,  ///< Waits for the user's confirmation; nothing is written before it.
      declined,  ///< The user chose "never" for this executable.
      installing,  ///< A confirmed installation is running.
      not_loaded,  ///< The add-on is current, but the running game has not loaded it.
      converting,  ///< Text game: approved and running, so it is converted.
      approved,  ///< Text game: approved; it is converted from its next start.
    };

    struct setup_outcome {
      // Its state is read only while the outcome publishes it (published_state_e::installation);
      // otherwise it carries the detail, the executable and whether the add-on or text helper is
      // present.
      installation_status installation;
      published_state_e state {published_state_e::installation};
      // What a ready_to_install or declined state offers to confirm: installation_identity, or
      // file_identity for a text game.
      std::string identity;
      // Text game: the owner's approval stands and the game is running, so it is converted,
      // with the helper's text or, where the helper is not running, with the picture's alone.
      bool convert {};
      // Text game: the helper did not come up this time and loading it is worth another try.
      bool retry_load {};
    };

    // Whether a game seen in front is the one setup has already dealt with. The same process is
    // dealt with again once it turns out to be a game of the other kind, because a game loads its
    // libraries one after another: the one that marks a text game can come late, and the add-on
    // later still. A text game without the add-on stays one, also when it unloads that library.
    [[nodiscard]] bool already_applied(const detected_game &applied, const detected_game &seen);

    // Whether the game in front runs the add-on its folder holds. A ReShade with limited add-on
    // support, one that has the add-on switched off and one that the game does not load all leave
    // a game without 3D of its own beside a current add-on. ReShade loads add-ons with the game's
    // first Direct3D device, which can come well after its window, so a game without the add-on is
    // looked at again before that is said. Not thread-safe.
    class addon_load_check {
    public:
      static constexpr std::chrono::seconds wait {30};

      // A game is seen for the first time, with what its folder holds. Only an add-on that is
      // current and was there before the game started can be missing from it.
      void begin(const detected_game &game, const installation_status &installation, std::chrono::steady_clock::time_point now);
      // The same game is seen again. Whether the add-on is missing, each time that changes what
      // the card has to say.
      [[nodiscard]] std::optional<bool> look(const detected_game &game, std::chrono::steady_clock::time_point now);

    private:
      std::optional<std::chrono::steady_clock::time_point> since_;  ///< Empty while nothing is missed.
      bool missing_ {};
    };

    // One confirmed detection. Writes only what the folder's state and the user's choice
    // permit: nothing for anti-cheat, an unconfirmed executable without the Sunshine add-on
    // (ready_to_install) or a declined executable; after an install confirmation, ReShade plus
    // the add-on in a fresh folder, or only the add-on where ReShade already exists; and an
    // update of an add-on that is already installed. Never creates a proxy otherwise.
    [[nodiscard]] setup_outcome apply_setup(
      const std::filesystem::path &executable,
      setup_decisions &decisions,
      const std::function<void(const std::string &detail)> &progress,
      const std::filesystem::path &bundle_directory = bundled_addon_directory()
    );

    // An installation remembered from before, at the host's start: the same update as after the
    // game has closed. A game that was declined, one that runs, one without the add-on and one
    // beside anti-cheat software, or whose folders cannot be checked for it, are left alone.
    [[nodiscard]] installation_status update_remembered_installation(
      const std::filesystem::path &executable,
      setup_decisions &decisions,
      const std::filesystem::path &bundle_directory = bundled_addon_directory()
    );

    // One confirmed detection of a text game. Nothing is ever written to its folder: the text
    // helper is loaded into the running process and ends with it. It is loaded only after the
    // user confirmed this executable, and never where `refusal` names a reason, which is where
    // anti-cheat software was found or could not be ruled out. Unlike an add-on installation
    // the confirmation is kept, because the helper must be loaded again at every start of the
    // game; "never" withdraws it. A game the helper cannot be loaded into is converted all the
    // same: the helper only adds the game's own text to what the host finds in the picture.
    // A game that composes its text itself (`helper` false) has nothing the helper could watch:
    // nothing is loaded into it, so nothing refuses it, and `load` only tells whether it runs.
    [[nodiscard]] setup_outcome apply_text_hook_setup(
      const std::filesystem::path &executable,
      setup_decisions &decisions,
      const std::function<std::string(const std::filesystem::path &executable)> &refusal,
      const std::function<text_hook::load_result()> &load,
      bool helper = true
    );

    // The state name the Web UI's Game 3D setup card reads: that of the published_state_e, or of
    // the installation_state_e it publishes.
    [[nodiscard]] std::string_view published_state_name(const setup_outcome &outcome);

    // Whether an outcome has the game converted. Empty where nobody answered: a helper refused
    // beside anti-cheat software, a changed file and a closed game leave a conversion as it is.
    [[nodiscard]] std::optional<bool> conversion_of(const setup_outcome &outcome);

    using own_stereo_e = ::reshade_bridge::own_stereo_e;

    // The program in front that the host converts once it has shown no 3D of its own: any that
    // fills the display, also one its owner chose. A recognised text game has its own question.
    [[nodiscard]] std::optional<detected_game> conversion_candidate(const std::optional<foreground_application> &application);

    // When that conversion begins and ends (docs/reshade-sbs.md, A game without 3D of its own).
    // Not thread-safe.
    class conversion_rule {
    public:
      enum class change_e {
        none,
        convert,
        stop,
      };

      // Working games needed up to 33 s from their first picture to their own 3D.
      static constexpr std::chrono::seconds wait {45};

      // One look at the program in front, with the word of its add-on, if one answers.
      // `never`: its owner answered so, and no add-on runs in it. `converting`: the capture path
      // converted it within the last seconds, so its own 3D has not reached the stream.
      [[nodiscard]] change_e observe(
        const std::optional<detected_game> &program,
        RECT capture_rect,
        std::optional<own_stereo_e> said,
        bool never,
        bool converting,
        std::chrono::steady_clock::time_point now
      );

    private:
      detection_confirmation without_3d_ {wait};
      std::optional<own_stereo_e> said_;
    };

    // Why the host converts a program by itself, for the card and the log. Empty where it does not.
    [[nodiscard]] std::string own_stereo_text(std::optional<own_stereo_e> said);

    // What the card shows while the host converts `program` by itself: the program's own card with
    // the reason added, or a card without an offer.
    void tell_conversion(setup_status_t &status, const detected_game &program, const std::string &reason);
  }  // namespace detail
}  // namespace platf::game3d
