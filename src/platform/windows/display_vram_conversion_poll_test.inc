/**
 * @file src/platform/windows/display_vram_conversion_poll_test.inc
 * @brief Test-only probe of the conversion poll.
 */
// Included inside platf::dxgi after d3d_base_encode_device.
// All headers are included at file scope by display_vram.cpp.
  namespace testing {
    class conversion_poll_probe_t::impl_t {
    public:
      explicit impl_t(std::optional<std::shared_future<std::vector<std::wstring>>> registry_future) {
        const char *dump_directory = std::getenv("APOLLO_SBS_DUMP");
        if (dump_directory && *dump_directory && config::sunshine.diagnostics_enabled) {
          throw std::invalid_argument("CPU conversion-poll probe requires diagnostic file triggers disabled");
        }
        // No init method is called: all D3D handles and the estimator remain empty.
        converter_ = std::make_unique<d3d_base_encode_device>();
        if (registry_future) {
          converter_->video_player_registry = std::make_unique<video_player::registry_t>(std::move(*registry_future));
        }
        converter_->sbs_dumper.set_button_request(button_);
      }

      ~impl_t() {
        clear_build();
      }

      conversion_poll_snapshot_t observe(
        const conversion_poll_inputs_t &inputs,
        const std::function<models::engine_build_status()> &read_model_status
      ) {
        if (!read_model_status) {
          throw std::invalid_argument("CPU conversion-poll probe requires a finite model-status reader");
        }
        if (converter_->device || converter_->device_ctx || converter_->depth_estimator) {
          throw std::logic_error("CPU conversion-poll probe acquired a graphics owner");
        }
        clear_build();
        if (inputs.build != conversion_poll_build_e::absent) {
          build_completion_.emplace();
          converter_->depth_estimator_build = build_completion_->get_future();
          if (inputs.build == conversion_poll_build_e::ready) {
            build_completion_->set_value({});
          }
        }
        converter_->sbs_mode = inputs.mode;
        converter_->host_sbs_renderer = inputs.renderer;
        converter_->authority.set_registry_ready_observed_for_test(inputs.registry_ready_observed);
        converter_->pending_matched_frame = inputs.depth_completion_pending ?
                                             &converter_->matched_frame_slots.front() : nullptr;
        converter_->depth_authority_reprocess_pending = inputs.depth_authority_reprocess_pending;
        converter_->subtitle_context_reprocess_pending = inputs.subtitle_context_reprocess_pending;
        converter_->stream_gamma_conversion_pending = inputs.stream_gamma_conversion_pending;
        converter_->stream_gamma_mode_ = inputs.white_query_due ? ::video::stream_gamma_mode_e::gamma_2_2 : ::video::stream_gamma_mode_e::windows_default;
        converter_->stream_gamma_white_query_at = inputs.white_query_due.value_or(false) ?
                                                    std::chrono::steady_clock::time_point::min() :
                                                    std::chrono::steady_clock::time_point::max();
        button_->store(inputs.dump_button_requested, std::memory_order_release);

        conversion_poll_model_read_t model_read {read_model_status};
        conversion_poll_model_read_scope_t scope {model_read};
        const bool needs_conversion = converter_->needs_conversion_poll();
        const bool build_valid = converter_->depth_estimator_build.valid();
        return {
          .needs_conversion = needs_conversion,
          .registry_present = static_cast<bool>(converter_->video_player_registry),
          .registry_ready = converter_->video_player_registry && converter_->video_player_registry->ready(),
          .registry_ready_observed = converter_->authority.registry_ready_observed(),
          .build_valid = build_valid,
          .build_ready = build_valid && converter_->depth_estimator_build.wait_for(std::chrono::seconds {0}) == std::future_status::ready,
          .estimator_present = static_cast<bool>(converter_->depth_estimator),
          .device_present = static_cast<bool>(converter_->device),
          .context_present = static_cast<bool>(converter_->device_ctx),
          .model_status_reads = model_read.calls,
        };
      }

    private:
      void clear_build() {
        if (converter_ && converter_->depth_estimator_build.valid()) {
          if (converter_->depth_estimator_build.wait_for(std::chrono::seconds {0}) != std::future_status::ready) {
            build_completion_->set_value({});
          }
          // Consume the actual empty future before the real converter destructor: it must not
          // hand test-owned work to the process-lifetime estimator retirement service.
          (void) converter_->depth_estimator_build.get();
        }
        build_completion_.reset();
      }

      std::shared_ptr<std::atomic<bool>> button_ = std::make_shared<std::atomic<bool>>(false);
      std::optional<std::promise<depth_pipeline_build_result_t>> build_completion_;
      std::unique_ptr<d3d_base_encode_device> converter_;
    };

    conversion_poll_probe_t::conversion_poll_probe_t(std::optional<std::shared_future<std::vector<std::wstring>>> registry_future):
        impl_(std::make_unique<impl_t>(std::move(registry_future))) {}

    conversion_poll_probe_t::~conversion_poll_probe_t() = default;

    conversion_poll_snapshot_t conversion_poll_probe_t::observe(
      const conversion_poll_inputs_t &inputs,
      const std::function<models::engine_build_status()> &read_model_status
    ) {
      return impl_->observe(inputs, read_model_status);
    }
  }  // namespace testing
