// SPDX-License-Identifier: GPL-3.0-only
// The per-Present status publication of provider::begin.
// Same TU as streamline_depth_provider.cpp; namespace-scope state and types stay there.
  namespace {
    // What provider::begin decided for this Present, as its status line reports it.
    struct present_report_inputs_t {
      api::command_list *commands;
      std::uint64_t present;
      depth_capture::status status;
      const depth_capture::capture_diagnostic &capture_info;
      const depth_capture::consumer_diagnostic &consumer;
      display_status display;
      const sunshine_game3d::depth_output::display_decision &update;
      std::uint64_t prior_depth_age;
      const char *path_name;
      bool previously_owned;
      bool available;
    };

    // Writes the status line when it is due and remembers what it reported.
    void report_present(state *data, const present_report_inputs_t &inputs) {
      const auto commands = inputs.commands;
      const auto present = inputs.present;
      const auto status = inputs.status;
      const auto &capture_info = inputs.capture_info;
      const auto &consumer = inputs.consumer;
      const auto display = inputs.display;
      const auto &update = inputs.update;
      const auto prior_depth_age = inputs.prior_depth_age;
      const auto path_name = inputs.path_name;
      const bool previously_owned = inputs.previously_owned;
      const bool available = inputs.available;
      const bool handoff_changed = display != data->last_display || consumer.result != data->last_consumer ||
        capture_info.selection != data->last_selection ||
        consumer.invalidation != data->last_loss || data->output.ready != data->last_output_ready;
      if (data->logging.due(sunshine_game3d::clock::game_now(), status != data->last_status ||
          capture_info.failure != data->last_capture_failure || handoff_changed, !previously_owned, !available)) {
        char text[2560]{};
        if (available) {
          selected_line line;
          line.path = path_name; line.status = status; line.output_ready = data->output.ready;
          line.output_projection_supplied = data->output.projection.supplied; line.display = display;
          line.present = present; line.command = commands->get_native();
          format_selected(text, sizeof(text), line, data->frame, consumer, capture_info);
        } else {
          // A failed acquisition has no output packet. Its zeroed fields say
          // nothing about the resource/camera that the provider actually tagged.
          format_held(text, sizeof(text), path_name, status, data->output.ready, display, capture_info,
            native_observer::counts());
        }
        append_selection(text, sizeof(text), capture_info, update, prior_depth_age, data->output.provided.jitter);
        {
          // The newest observation loss explains a revoked or missing capture;
          // an absent journal entry is not evidence that nothing was lost.
          const auto revision = sunshine_streamline::depth_observation_revision();
          sunshine_streamline::loss_diagnostics::event loss{};
          const bool known = revision && sunshine_streamline::query_depth_observation_loss(revision, loss);
          const auto since = revision >= data->logged_loss_revision ? revision - data->logged_loss_revision : 0;
          data->logged_loss_revision = revision;
          append_loss(text, sizeof(text), known, loss, known ? sunshine_game3d::clock::game_now() - loss.tick : 0, since);
        }
        append_refusals(text, sizeof(text), sunshine_streamline::query_depth_refusals(true));
        sunshine_log::message(reshade::log::level::info, text);
        data->last_status = status;
        data->last_selection = capture_info.selection;
        data->last_capture_failure = capture_info.failure;
        data->last_display = display;
        data->last_consumer = consumer.result;
        data->last_loss = consumer.invalidation;
        data->last_output_ready = data->output.ready;
      }
    }
  }
