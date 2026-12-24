/**
 * @file src/platform/windows/display_vram_model_preparation_test.inc
 * @brief Test-only model preparation converter and native pacing fixtures.
 */
// Included inside platf::dxgi after d3d_base_encode_device.
// All headers are included at file scope by display_vram.cpp.
  namespace testing {
    namespace {
      using Microsoft::WRL::ComPtr;

      void preparation_fixture_require(bool condition, const char *message) {
        if (!condition) {
          throw std::runtime_error(message);
        }
      }

      void preparation_fixture_hr(HRESULT status, const char *message) {
        if (FAILED(status)) {
          throw std::runtime_error(std::string(message) + ": " + std::to_string(static_cast<long>(status)));
        }
      }

      ComPtr<IDXGIAdapter1> preparation_fixture_adapter(const model_preparation_adapter_t &required) {
        preparation_fixture_require((required.luid_low || required.luid_high) && required.vendor_id && required.device_id,
          "Preparation probe requires explicit adapter identity");
        ComPtr<IDXGIFactory1> factory;
        preparation_fixture_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "Preparation DXGI factory failed");
        ComPtr<IDXGIAdapter1> selected;
        unsigned matches = 0;
        for (UINT index = 0; index != 64u; ++index) {
          ComPtr<IDXGIAdapter1> candidate;
          const auto status = factory->EnumAdapters1(index, &candidate);
          if (status == DXGI_ERROR_NOT_FOUND) {
            preparation_fixture_require(matches == 1u, "Preparation adapter identity missing or ambiguous");
            return selected;
          }
          preparation_fixture_hr(status, "Preparation adapter enumeration failed");
          DXGI_ADAPTER_DESC1 description {};
          preparation_fixture_hr(candidate->GetDesc1(&description), "Preparation adapter description failed");
          if (description.AdapterLuid.LowPart != required.luid_low || description.AdapterLuid.HighPart != required.luid_high) {
            continue;
          }
          preparation_fixture_require(description.VendorId == required.vendor_id && description.DeviceId == required.device_id &&
              !(description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE),
            "Preparation adapter hardware identity differs");
          selected = candidate;
          ++matches;
        }
        throw std::runtime_error("Preparation adapter census exceeded its finite bound");
      }

      void preparation_fixture_device_adapter(ID3D11Device *device, const model_preparation_adapter_t &required) {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC description {};
        preparation_fixture_hr(device->QueryInterface(IID_PPV_ARGS(&dxgi)), "Preparation device DXGI query failed");
        preparation_fixture_hr(dxgi->GetAdapter(&adapter), "Preparation device adapter query failed");
        preparation_fixture_hr(adapter->GetDesc(&description), "Preparation actual adapter description failed");
        preparation_fixture_require(description.AdapterLuid.LowPart == required.luid_low && description.AdapterLuid.HighPart == required.luid_high &&
            description.VendorId == required.vendor_id && description.DeviceId == required.device_id,
          "Preparation actual D3D device differs from explicit adapter");
      }

      struct preparation_fixture_display_t final: display_vram_t {
        native_pacing_fixture_t native_pacing;

        bool is_hdr() override { return native_pacing.scrgb; }
        bool get_hdr_metadata(SS_HDR_METADATA &) override { return false; }
        capture_e snapshot(const pull_free_image_cb_t &, std::shared_ptr<platf::img_t> &, std::chrono::milliseconds, bool) override {
          throw std::logic_error("Preparation probe must never enter physical capture");
        }
        capture_e release_snapshot() override {
          throw std::logic_error("Preparation probe owns no physical capture");
        }
      };
    }  // namespace

    std::shared_ptr<display_vram_t> make_native_pacing_display(
      const model_preparation_adapter_t &required, unsigned width, unsigned height,
      const native_pacing_fixture_t &probe
    ) {
      const auto adapter = preparation_fixture_adapter(required);
      preparation_fixture_require(platf::dxgi::init() == 0, "Native pacing shader initialization failed");
      auto display = platf::make_unarmed_capture_display<preparation_fixture_display_t>();
      display->native_pacing = probe;
      adapter->AddRef();
      display->adapter.reset(adapter.Get());
      display->width = display->width_before_rotation = width;
      display->height = display->height_before_rotation = height;
      display->env_width = width;
      display->env_height = height;
      display->offset_x = display->offset_y = 0;
      display->display_rotation = DXGI_MODE_ROTATION_IDENTITY;
      display->capture_format = probe.scrgb ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
      display->next_image_id = 1u;
      constexpr D3D_FEATURE_LEVEL levels[] {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
      preparation_fixture_hr(
        D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
          levels, 2u, D3D11_SDK_VERSION, &display->device, &display->feature_level, &display->device_ctx),
        "Native pacing capture device creation failed"
      );
      preparation_fixture_device_adapter(display->device.get(), required);
      return display;
    }

    std::shared_ptr<platf::img_t> upload_native_pacing_image(
      display_vram_t &display, std::span<const std::uint32_t> pixel_words
    ) {
      const unsigned words = display.capture_format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 2u : 1u;
      preparation_fixture_require(pixel_words.size() == std::size_t(display.width) * display.height * words,
        "Native pacing source shape differs from its capture device");
      auto image = display.alloc_img();
      preparation_fixture_require(image && display.complete_img(image.get(), false) == 0,
        "Native pacing shared image allocation failed");
      auto &native = static_cast<img_d3d_t &>(*image);
      detail::keyed_mutex_lock_t lock {native.capture_mutex.get()};
      preparation_fixture_require(lock.lock() == S_OK, "Native pacing capture image keyed mutex failed");
      display.device_ctx->UpdateSubresource(native.capture_texture.get(), 0u, nullptr,
        pixel_words.data(), native.row_pitch, 0u);
      display.device_ctx->Flush();
      native.blank = false;
      return image;
    }

    class native_pacing_local_converter_t::impl_t {
    public:
      impl_t(std::shared_ptr<display_vram_t> display, ::video::sbs_mode_e mode) {
        const auto *fixture = dynamic_cast<const preparation_fixture_display_t *>(display.get());
        preparation_fixture_require(fixture != nullptr, "Local pacing converter requires a native pacing display");
        const auto width = mode == ::video::SBS_AI ? 2 * display->width : display->width;
        const auto height = display->height;
        config::video_t::sbs_t settings;
        // The local presenter's own production RGB converter initialization.
        preparation_fixture_require(
          converter_.init(display, display->adapter.get(), pix_fmt_e::nv12) == 0 &&
            converter_.init_rgb_output(width, height, mode, settings, ready_event_) == 0,
          "Local pacing RGB converter initialization failed"
        );
        converter_.test_native_pacing = fixture->native_pacing;
        converter_.test_observer = fixture->native_pacing.converter_observer;
        D3D11_TEXTURE2D_DESC description {};
        description.Width = static_cast<UINT>(width);
        description.Height = static_cast<UINT>(height);
        description.MipLevels = description.ArraySize = description.SampleDesc.Count = 1u;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        preparation_fixture_hr(converter_.device->CreateTexture2D(&description, nullptr, &target_), "Local pacing output allocation failed");
        preparation_fixture_hr(converter_.device->CreateRenderTargetView(target_.Get(), nullptr, &target_rtv_), "Local pacing output RTV failed");
      }

      bool convert(platf::img_t &image, const std::chrono::steady_clock::time_point presentation_target) {
        return converter_.convert_rgb(image, target_.Get(), target_rtv_.Get(), false, presentation_target) ==
               d3d_base_encode_device::rgb_conversion_e::converted;
      }

      void fail_depth_pipeline_flat() {
        converter_.fail_depth_pipeline_flat();
      }

      bool estimator_present() const {
        return static_cast<bool>(converter_.depth_estimator);
      }

      std::size_t parked_failed_estimators() const {
        return converter_.failed_depth_estimators.size();
      }

      ID3D11Device *device() const {
        return const_cast<ID3D11Device *>(converter_.device.get());
      }

    private:
      std::shared_ptr<safe::event_t<bool>> ready_event_ = std::make_shared<safe::event_t<bool>>();
      d3d_base_encode_device converter_;
      ComPtr<ID3D11Texture2D> target_;
      ComPtr<ID3D11RenderTargetView> target_rtv_;
    };

    native_pacing_local_converter_t::native_pacing_local_converter_t(
      std::shared_ptr<display_vram_t> display,
      ::video::sbs_mode_e mode
    ):
        impl_(std::make_unique<impl_t>(std::move(display), mode)) {
    }

    native_pacing_local_converter_t::~native_pacing_local_converter_t() = default;

    bool native_pacing_local_converter_t::convert(
      platf::img_t &image,
      const std::chrono::steady_clock::time_point presentation_target
    ) {
      return impl_->convert(image, presentation_target);
    }

    void native_pacing_local_converter_t::fail_depth_pipeline_flat() {
      impl_->fail_depth_pipeline_flat();
    }

    bool native_pacing_local_converter_t::estimator_present() const {
      return impl_->estimator_present();
    }

    std::size_t native_pacing_local_converter_t::parked_failed_estimators() const {
      return impl_->parked_failed_estimators();
    }

    ID3D11Device *native_pacing_local_converter_t::device() const {
      return impl_->device();
    }

    model_preparation_memory_t query_model_preparation_memory(const model_preparation_adapter_t &required) {
      const auto adapter = preparation_fixture_adapter(required);
      DXGI_ADAPTER_DESC1 description {};
      preparation_fixture_hr(adapter->GetDesc1(&description), "Preparation memory adapter description failed");
      model_preparation_memory_t result;
      result.adapter = required;
      result.description = platf::to_utf8(description.Description);
      ComPtr<IDXGIAdapter3> adapter3;
      preparation_fixture_hr(adapter.As(&adapter3), "Preparation process memory interface unavailable");
      result.local_status = adapter3->QueryVideoMemoryInfo(0u, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &result.local);
      result.nonlocal_status = adapter3->QueryVideoMemoryInfo(0u, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &result.nonlocal);
      return result;
    }

    class model_preparation_converter_t::impl_t {
    public:
      explicit impl_t(model_preparation_converter_request_t request):
          request_(std::move(request)),
          owner_thread_(std::this_thread::get_id()),
          ready_event_(std::make_shared<safe::event_t<bool>>()) {
        const auto width = request_.width, height = request_.height;
        preparation_fixture_require(width && height && width <= 4096u && height <= 4096u &&
            request_.bgra.size() == std::size_t(width) * height * 4u,
          "Preparation probe source shape or immutable bytes invalid");
        const auto attributes = GetFileAttributesW(request_.output_root.c_str());
        preparation_fixture_require(request_.output_root.is_absolute() && attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & FILE_ATTRIBUTE_DIRECTORY) && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT),
          "Preparation probe requires an owned absolute ordinary output directory");
        source_artifact_ = write_artifact("source.bgra8", request_.bgra.data(), request_.bgra.size(), width, height);

        const auto adapter = preparation_fixture_adapter(request_.adapter);
        preparation_fixture_require(::platf::dxgi::init() == 0, "Preparation platform shader initialization failed");
        display_ = std::make_shared<preparation_fixture_display_t>();
        display_->width = display_->width_before_rotation = width;
        display_->height = display_->height_before_rotation = height;
        display_->env_width = width;
        display_->env_height = height;
        display_->offset_x = display_->offset_y = 0;
        display_->display_rotation = DXGI_MODE_ROTATION_IDENTITY;
        display_->capture_format = DXGI_FORMAT_B8G8R8A8_UNORM;
        display_->next_image_id = 1u;
        constexpr D3D_FEATURE_LEVEL levels[] {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        preparation_fixture_hr(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
          levels, 2u, D3D11_SDK_VERSION, &display_->device, nullptr, &display_->device_ctx), "Preparation source device creation failed");
        preparation_fixture_device_adapter(display_->device.get(), request_.adapter);
        converter_ = std::make_unique<d3d_base_encode_device>();
        preparation_fixture_require(converter_->init(display_, adapter.Get(), pix_fmt_e::nv12) == 0, "Preparation actual converter initialization failed");
        preparation_fixture_device_adapter(converter_->device.get(), request_.adapter);
        test_context_ = {width, height, 0x5052455041524531ull};
        if (request_.hard_disabled_dirty_source) {
          preparation_fixture_require(!request_.production_observer_path, "Dirty source probe requires the synthetic context");
          // The existing zero-instance branch disables subtitles without native authority.
          test_context_.instance = 0u;
          test_context_.borrow_matched_capture = true;
          damage_history_ = std::make_shared<detail::ddup_damage_history_t>();
        }
        if (request_.production_observer_path) {
          preparation_fixture_require(request_.registry_executables.valid(), "Production-observer probe requires its finite registry future");
          converter_->test_registry_executables = request_.registry_executables;
        } else {
          converter_->test_context = &test_context_;
          converter_->authority.set_test_context(&test_context_);
        }
        converter_->test_observer = {this, &impl_t::record};

        image_ = display_->alloc_img();
        preparation_fixture_require(image_ && display_->complete_img(image_.get(), false) == 0, "Preparation shared source image allocation failed");
        auto &image = static_cast<img_d3d_t &>(*image_);
        preparation_fixture_require(image.capture_mutex.get() != nullptr, "Preparation source keyed mutex unavailable");
        preparation_fixture_require(image.capture_mutex->AcquireSync(0u, 5000u) == S_OK, "Preparation immutable source mutex failed");
        {
          auto release = util::fail_guard([&image]() { image.capture_mutex->ReleaseSync(0u); });
          display_->device_ctx->UpdateSubresource(image.capture_texture.get(), 0u, nullptr, request_.bgra.data(), width * 4u, 0u);
          display_->device_ctx->Flush();
        }
        ++source_uploads_;
        if (damage_history_) {
          image.ddup_damage = damage_history_->commit({true, {{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)}}});
        }
        image.blank = false;
        const auto stamp = std::chrono::steady_clock::now();
        image_->frame_timestamp = stamp;
        image_->content_timestamp = stamp;
        set_mode(::video::SBS_OFF);
      }

      ~impl_t() {
        // The real destructor transfers GPU construction/teardown to its existing tracked owner.
        // Destroy it while observer state, the source and the synthetic context still exist.
        converter_.reset();
      }

      void set_mode(::video::sbs_mode_e mode) {
        assert_owner();
        preparation_fixture_require(mode == ::video::SBS_OFF || mode == ::video::SBS_GAME_MONO || mode == ::video::SBS_AI,
          "Preparation probe supports flat, no-provider Game mono and actual Host AI only");
        const auto output_width = mode == ::video::SBS_AI ? request_.width * 2u : request_.width;
        // Only synchronous initialization sees this finite external factory edge. The real
        // Game branch still runs; unsupported transport creates no ReShade receiver/provider.
        config::video_t::sbs_t settings;
        {
          auto *previous = std::exchange(active_model_preparation_watch_probe, &watch_probe_);
          auto restore_watch = util::fail_guard([previous]() { active_model_preparation_watch_probe = previous; });
          if (mode == ::video::SBS_GAME_MONO) {
            // Local RGB Game mode always offers transport. Exercise the shared
            // initialization path with this probe's explicit no-provider contract.
            preparation_fixture_require(converter_->init_output({
              .width = static_cast<int>(output_width),
              .height = static_cast<int>(request_.height),
              .sbs_mode_param = mode,
              .settings = settings,
              .depth_pipeline_ready_event = ready_event_,
              .rgb_only = true,
              .game_transport_supported = false,
              .game_width = static_cast<int>(output_width / 2u),
              .game_height = static_cast<int>(request_.height),
            }) == 0, "Preparation no-provider Game mode initialization failed");
          } else {
            preparation_fixture_require(converter_->init_rgb_output(static_cast<int>(output_width), static_cast<int>(request_.height),
              mode, settings, ready_event_) == 0, "Preparation actual RGB mode initialization failed");
          }
        }
        preparation_fixture_require(!converter_->game_export.receiver, "Preparation probe unexpectedly constructed a provider receiver");
        target_.Reset();
        target_rtv_.Reset();
        D3D11_TEXTURE2D_DESC description {};
        description.Width = output_width;
        description.Height = request_.height;
        description.MipLevels = description.ArraySize = description.SampleDesc.Count = 1u;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        preparation_fixture_hr(converter_->device->CreateTexture2D(&description, nullptr, &target_), "Preparation output allocation failed");
        preparation_fixture_hr(converter_->device->CreateRenderTargetView(target_.Get(), nullptr, &target_rtv_), "Preparation output RTV failed");
        constexpr float clear[4] {};
        converter_->device_ctx->ClearRenderTargetView(target_rtv_.Get(), clear);
        output_width_ = output_width;
        draw_ = {};
      }

      model_preparation_converter_snapshot_t observe() const {
        assert_owner();
        auto result = draw_;
        result.conversions = conversions_;
        result.source_uploads = source_uploads_;
        result.source_stamp_ticks = image_->frame_timestamp ? image_->frame_timestamp->time_since_epoch().count() : 0;
        result.content_stamp_ticks = image_->content_timestamp ? image_->content_timestamp->time_since_epoch().count() : 0;
        if (const auto stamp = converter_->rendered_content_timestamp()) {
          result.rendered_stamp_ticks = stamp->time_since_epoch().count();
        }
        result.mode = converter_->sbs_mode;
        result.model_status = models::tensorrt_model_prepare_status(::video::host_sbs_v2_depth_model());
        result.renderer = converter_->host_sbs_renderer;
        result.pipeline_ready = ready_event_->peek();
        result.build_pending = converter_->has_pending_depth_pipeline_build();
        result.estimator_present = static_cast<bool>(converter_->depth_estimator);
        result.estimator_valid = result.estimator_present && converter_->depth_estimator->is_valid();
        result.estimator_terminal = result.estimator_present && converter_->depth_estimator->has_terminal_failure();
        result.subtitle_warp_ready = converter_->host_sbs_pass.subtitles_ready();
        result.v2_live_warp_seen = converter_->v2_live_warp_seen;
        result.latest_lineage_authenticated = converter_->latest_v2_lineage.authenticated();
        result.latest_lineage_known_depth = converter_->latest_v2_lineage.known_depth();
        const auto &lineage = converter_->latest_v2_lineage;
        result.receipt = lineage.receipt;
        result.latest_lineage_receipt_present = lineage.receipt.has_value();
        result.latest_lineage_receipt_depth_cache_authorized = lineage.receipt && lineage.receipt->depth_cache_authorized();
        const auto &publication = lineage.estimate().publication;
        result.latest_lineage_receipt_matches_publication = lineage.receipt && models::host_sbs_gpu_completion_receipt::matches_publication(*lineage.receipt, publication);
        result.latest_lineage_publication_frame_id = publication.frame_id;
        result.sbs_frame_sequence = converter_->sbs_frame_sequence;
        result.flat_outputs = converter_->matched_stats.output_flat();
        result.warped_outputs = converter_->matched_stats.output_warped_new();
        result.repeat_outputs = converter_->matched_stats.output_packed_repeat();
        result.setup_watch_factory_calls = watch_probe_.calls;
        result.setup_watch_tokens_alive = watch_probe_.token.use_count();
        result.setup_watch_rect = watch_probe_.last_rect;
        result.setup_watch_present = static_cast<bool>(converter_->game_export.setup_watch);
        result.receiver_present = static_cast<bool>(converter_->game_export.receiver);
        result.production_observer_path = converter_->test_context == nullptr;
        result.registry_present = static_cast<bool>(converter_->video_player_registry);
        result.registry_ready = result.registry_present && converter_->video_player_registry->ready();
        result.registry_ready_observed = converter_->authority.registry_ready_observed();
        result.registry_factory_calls = converter_->test_registry_factory_calls;
        result.registry_consumption_eligible = detail::host_sbs_window_authority_observation_needed(
          result.estimator_present,
          models::host_sbs_renderer_uses_depth_pipeline(converter_->host_sbs_renderer)
        );
        result.pipeline_enabled = converter_->sbs_mode != ::video::SBS_OFF && models::host_sbs_renderer_uses_depth_pipeline(converter_->host_sbs_renderer);
        result.depth_completion_pending = converter_->pending_matched_frame != nullptr;
        result.authority_reprocess_pending = converter_->depth_authority_reprocess_pending;
        result.subtitle_reprocess_pending = converter_->subtitle_context_reprocess_pending;
        result.dump_pending = converter_->sbs_dumper.needs_conversion_poll();
        result.gamma_pending = converter_->stream_gamma_conversion_pending;
        result.gamma_white_query_due =
          converter_->stream_gamma_mode_ != ::video::stream_gamma_mode_e::windows_default &&
          std::chrono::steady_clock::now() >= converter_->stream_gamma_white_query_at;
        return result;
      }

      model_preparation_converter_snapshot_t convert_retained() {
        assert_owner();
        const bool sampled_ready = ready_event_->peek();
        preparation_fixture_require(converter_->convert_rgb(*image_, target_.Get(), target_rtv_.Get(), false, std::nullopt) == d3d_base_encode_device::rgb_conversion_e::converted,
          "Preparation actual retained-source conversion failed");
        ++conversions_;
        if (sampled_ready) {
          (void) ready_event_->try_pop();
        }
        return observe();
      }

      bool needs_conversion_poll() const {
        assert_owner();
        return converter_->needs_conversion_poll();
      }

      bool pipeline_ready() const {
        assert_owner();
        return ready_event_->peek();
      }

      model_preparation_artifact_t snapshot_output(std::string_view label) {
        assert_owner();
        preparation_fixture_require(!label.empty() && label.size() <= 48u && std::all_of(label.begin(), label.end(), [](unsigned char value) {
          return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '-';
        }), "Preparation artifact label invalid");
        D3D11_TEXTURE2D_DESC description {};
        target_->GetDesc(&description);
        description.Usage = D3D11_USAGE_STAGING;
        description.BindFlags = 0u;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        preparation_fixture_hr(converter_->device->CreateTexture2D(&description, nullptr, &staging), "Preparation output staging allocation failed");
        converter_->device_ctx->CopyResource(staging.Get(), target_.Get());
        std::vector<std::uint8_t> bytes(std::size_t(output_width_) * request_.height * 4u);
        D3D11_MAPPED_SUBRESOURCE mapped {};
        preparation_fixture_hr(converter_->device_ctx->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped), "Preparation explicit output readback failed");
        {
          auto unmap = util::fail_guard([&]() { converter_->device_ctx->Unmap(staging.Get(), 0u); });
          preparation_fixture_require(mapped.RowPitch >= output_width_ * 4u, "Preparation output readback pitch invalid");
          for (std::uint32_t row = 0; row != request_.height; ++row) {
            std::memcpy(bytes.data() + std::size_t(row) * output_width_ * 4u,
              static_cast<const std::uint8_t *>(mapped.pData) + std::size_t(row) * mapped.RowPitch, output_width_ * 4u);
          }
        }
        return write_artifact(std::string(label) + ".bgra8", bytes.data(), bytes.size(), output_width_, request_.height);
      }

      void upload_dirty_source(std::span<const std::uint8_t> bgra, const RECT &damage) {
        assert_owner();
        preparation_fixture_require(damage_history_ && bgra.size() == request_.bgra.size() && damage.left >= 0 && damage.top >= 0 && damage.right <= static_cast<LONG>(request_.width) && damage.bottom <= static_cast<LONG>(request_.height) && damage.left < damage.right && damage.top < damage.bottom, "Dirty source probe requires bounded known damage");
        bool changed = false;
        for (std::uint32_t y = 0; y != request_.height; ++y) {
          for (std::uint32_t x = 0; x != request_.width; ++x) {
            const auto offset = (std::size_t(y) * request_.width + x) * 4u;
            if (std::memcmp(bgra.data() + offset, request_.bgra.data() + offset, 4u) != 0) {
              preparation_fixture_require(x >= static_cast<unsigned>(damage.left) && x < static_cast<unsigned>(damage.right) && y >= static_cast<unsigned>(damage.top) && y < static_cast<unsigned>(damage.bottom), "Changed pixels escape declared damage");
              changed = true;
            }
          }
        }
        preparation_fixture_require(changed, "Dirty source probe refuses identical uploads");
        // Retain A's immutable pool image while the real matched lineage owns it. B is a
        // distinct shared capture allocation, as on the ordinary borrowed-capture path.
        auto replacement = display_->alloc_img();
        preparation_fixture_require(replacement && display_->complete_img(replacement.get(), false) == 0, "Dirty source allocation failed");
        auto &image = static_cast<img_d3d_t &>(*replacement);
        preparation_fixture_require(image.capture_mutex->AcquireSync(0u, 5000u) == S_OK, "Dirty source capture mutex failed");
        {
          auto release = util::fail_guard([&image]() {
            image.capture_mutex->ReleaseSync(0u);
          });
          display_->device_ctx->UpdateSubresource(image.capture_texture.get(), 0u, nullptr, bgra.data(), request_.width * 4u, 0u);
          display_->device_ctx->Flush();
        }
        request_.bgra.assign(bgra.begin(), bgra.end());
        image.ddup_damage = damage_history_->commit({true, {damage}});
        image.blank = false;
        replacement->frame_timestamp = replacement->content_timestamp = std::chrono::steady_clock::now();
        image_ = std::move(replacement);
        ++source_uploads_;
        draw_ = {};
        drawn_source_.Reset();
      }

      bool drawn_source_matches_upload() const {
        assert_owner();
        if (!drawn_source_) {
          return false;
        }
        ComPtr<ID3D11Resource> resource;
        drawn_source_->GetResource(&resource);
        ComPtr<ID3D11Texture2D> texture;
        preparation_fixture_hr(resource.As(&texture), "Draw source is not a texture");
        D3D11_TEXTURE2D_DESC description {};
        texture->GetDesc(&description);
        preparation_fixture_require(description.Width == request_.width && description.Height == request_.height && description.Format == DXGI_FORMAT_B8G8R8A8_UNORM, "Unexpected actual draw source shape");
        description.Usage = D3D11_USAGE_STAGING;
        description.BindFlags = description.MiscFlags = 0u;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        preparation_fixture_hr(converter_->device->CreateTexture2D(&description, nullptr, &staging), "Draw source staging failed");
        ComPtr<IDXGIKeyedMutex> mutex;
        preparation_fixture_hr(texture.As(&mutex), "Borrowed draw source keyed mutex unavailable");
        preparation_fixture_require(mutex->AcquireSync(0u, 5000u) == S_OK, "Draw source readback mutex failed");
        auto release = util::fail_guard([&]() { mutex->ReleaseSync(0u); });
        converter_->device_ctx->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped {};
        preparation_fixture_hr(converter_->device_ctx->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped), "Draw source readback failed");
        auto unmap = util::fail_guard([&]() {
          converter_->device_ctx->Unmap(staging.Get(), 0u);
        });
        preparation_fixture_require(mapped.RowPitch >= request_.width * 4u, "Draw source pitch invalid");
        for (std::uint32_t y = 0; y != request_.height; ++y) {
          if (std::memcmp(static_cast<const std::uint8_t *>(mapped.pData) + std::size_t(y) * mapped.RowPitch, request_.bgra.data() + std::size_t(y) * request_.width * 4u, request_.width * 4u) != 0) {
            return false;
          }
        }
        return true;
      }

      model_preparation_artifact_t source_artifact() const {
        assert_owner();
        return source_artifact_;
      }

      model_preparation_memory_t memory() const {
        assert_owner();
        return query_model_preparation_memory(request_.adapter);
      }

    private:
      void assert_owner() const {
        preparation_fixture_require(std::this_thread::get_id() == owner_thread_, "Preparation converter used outside its D3D owner");
      }

      model_preparation_artifact_t write_artifact(const std::string &name, const std::uint8_t *bytes, std::size_t size,
        std::uint32_t width, std::uint32_t height) const {
        const auto path = request_.output_root / name;
        preparation_fixture_require(!std::filesystem::exists(path), "Preparation probe refuses artifact overwrite");
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char *>(bytes), static_cast<std::streamsize>(size));
        output.flush();
        preparation_fixture_require(output.good(), "Preparation probe artifact write failed");
        output.close();
        const auto hash = models::file_sha256_hex(path);
        preparation_fixture_require(hash.size() == 64u, "Preparation probe artifact hash failed");
        return {path, hash, width, height, width * 4u};
      }

      static void record(void *state, const converter_test_observer::event_t &event) noexcept {
        auto &self = *static_cast<impl_t *>(state);
        if (event.kind == converter_test_observer::event_e::admission) {
          self.draw_.last_admission_gpu_undecided = event.gpu_undecided;
          self.draw_.last_admission_optional_work = event.optional_work;
        }
        if (event.kind != converter_test_observer::event_e::draw) {
          return;
        }
        if (self.request_.hard_disabled_dirty_source) {
          self.drawn_source_ = event.draw_source;
        }
        self.draw_.last_draw_present = true;
        self.draw_.last_draw_flat = event.flat;
        self.draw_.last_draw_repeat = event.repeat;
        self.draw_.last_draw_publication_current = event.publication_current;
        self.draw_.last_draw_ema_motion_mask_present = event.ema_motion_mask != nullptr;
        self.draw_.last_draw_model_frame = event.model_frame;
        self.draw_.last_draw_observation_us = event.observation_us;
        self.draw_.last_draw_expected_work = event.publication.expected_work;
        self.draw_.last_draw_host_subtitle_outcome = static_cast<std::uint32_t>(event.publication.host_subtitle_outcome);
        self.draw_.last_draw_source_stamp_ticks = event.source_stamp_ticks;
        self.draw_.last_draw_content_stamp_ticks = event.content_stamp_ticks;
        self.draw_.last_draw_current_source_stamp_ticks = event.current_source_stamp_ticks;
        self.draw_.last_draw_current_content_stamp_ticks = event.current_content_stamp_ticks;
      }

      model_preparation_converter_request_t request_;
      std::thread::id owner_thread_;
      std::shared_ptr<safe::event_t<bool>> ready_event_;
      model_preparation_watch_probe_t watch_probe_;
      converter_test_observer::context_t test_context_;
      model_preparation_converter_snapshot_t draw_;
      model_preparation_artifact_t source_artifact_;
      std::shared_ptr<detail::ddup_damage_history_t> damage_history_;
      ComPtr<ID3D11ShaderResourceView> drawn_source_;
      std::shared_ptr<preparation_fixture_display_t> display_;
      std::shared_ptr<platf::img_t> image_;
      ComPtr<ID3D11Texture2D> target_;
      ComPtr<ID3D11RenderTargetView> target_rtv_;
      std::uint32_t output_width_ = 0;
      std::uint64_t conversions_ = 0;
      std::uint64_t source_uploads_ = 0;
      std::unique_ptr<d3d_base_encode_device> converter_;
    };

    model_preparation_converter_t::model_preparation_converter_t(model_preparation_converter_request_t request):
        impl_(std::make_unique<impl_t>(std::move(request))) {}
    model_preparation_converter_t::~model_preparation_converter_t() = default;
    void model_preparation_converter_t::set_mode(::video::sbs_mode_e mode) { impl_->set_mode(mode); }
    model_preparation_converter_snapshot_t model_preparation_converter_t::observe() const { return impl_->observe(); }
    model_preparation_converter_snapshot_t model_preparation_converter_t::convert_retained() { return impl_->convert_retained(); }
    bool model_preparation_converter_t::needs_conversion_poll() const { return impl_->needs_conversion_poll(); }
    bool model_preparation_converter_t::pipeline_ready() const { return impl_->pipeline_ready(); }
    model_preparation_artifact_t model_preparation_converter_t::snapshot_output(std::string_view label) { return impl_->snapshot_output(label); }

    void model_preparation_converter_t::upload_dirty_source(std::span<const std::uint8_t> bgra, const RECT &damage) {
      impl_->upload_dirty_source(bgra, damage);
    }

    bool model_preparation_converter_t::drawn_source_matches_upload() const {
      return impl_->drawn_source_matches_upload();
    }
    model_preparation_artifact_t model_preparation_converter_t::source_artifact() const { return impl_->source_artifact(); }
    model_preparation_memory_t model_preparation_converter_t::memory() const { return impl_->memory(); }
  }  // namespace testing
