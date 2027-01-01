#include <gtest/gtest.h>

#include "src/config.h"
#include "src/sbs_perf.h"
#include "src/globals.h"
#include "src/host_sbs/v2_geometry.h"
#include "src/live_model_preparation.h"
#include "src/platform/common.h"
#include "src/platform/windows/capture_timing.h"
#include "src/platform/windows/display.h"
#include "src/platform/windows/display_vram_internal.h"
#include "src/platform/windows/host_sbs_converter_test_observer.h"
#include "src/platform/windows/misc.h"
#include "src/platform/windows/model_preparation_converter_test.h"
#include "src/platform/windows/sbs_debug_dump_staging.h"
#include "src/utility.h"
#include "src/video_capture_test.h"
#include "tests/tests_log_checker.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <wrl/client.h>

namespace {
  using namespace std::chrono_literals;
  using clock_t = std::chrono::steady_clock;
  namespace fixture = platf::dxgi::testing;

  std::optional<fixture::model_preparation_adapter_t> nvidia_adapter() {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
      return std::nullopt;
    }
    for (UINT index = 0;; ++index) {
      Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
      if (FAILED(factory->EnumAdapters1(index, &adapter))) {
        return std::nullopt;
      }
      DXGI_ADAPTER_DESC1 description {};
      if (SUCCEEDED(adapter->GetDesc1(&description)) && description.VendorId == 0x10deu &&
          !(description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
        return fixture::model_preparation_adapter_t {
          description.AdapterLuid.LowPart, description.AdapterLuid.HighPart,
          description.VendorId, description.DeviceId
        };
      }
    }
  }

  TEST(LiveHostSbsPacingGpuTest, IdleDesktopWakeServicesRecoveryWithoutAnExtraPicture) {
    const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
    if (!enabled || std::string_view {enabled} != "1") {
      GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA integration check.";
    }

    // Use a long, valid idle interval so the keepalive cannot satisfy the request.
    const auto previous_minimum_fps = config::video.minimum_fps_target;
    config::video.minimum_fps_target = 0.05;
    const auto restore_minimum_fps = util::fail_guard([previous_minimum_fps] {
      config::video.minimum_fps_target = previous_minimum_fps;
    });
    const auto adapter = nvidia_adapter();
    ASSERT_TRUE(adapter);
    constexpr unsigned width = 640, height = 480;
    auto display = fixture::make_native_pacing_display(*adapter, width, height);
    auto first = fixture::upload_native_pacing_image(*display, std::vector<std::uint32_t>(width * height, 0xff3853a0u));
    ASSERT_TRUE(first);

    auto mail = std::make_shared<safe::mail_raw_t>();
    auto images = std::make_shared<video::img_event_t::element_type>();
    auto packets = std::make_shared<video::packet_queue_t::element_type>();
    auto shutdown = mail->event<bool>(mail::shutdown);
    auto idr = mail->event<bool>(mail::idr);
    video::config_t config {};
    config.width = width;
    config.height = height;
    config.framerate = 60;
    config.framerateX100 = 6000;
    config.encodingFramerate = 60000;
    config.bitrate = 10000;
    config.slicesPerFrame = 1;
    config.numRefFrames = 1;
    config.encoderCscMode = 2;
    config.videoFormat = 1;
    config.sbs_mode = video::SBS_OFF;
    config.stream_gamma_state = std::make_shared<video::stream_gamma_publisher_t>();
    config.encode_wake = std::make_shared<video::encode_wake_t>();

    unsigned idle_waits = 0;
    video::detail::native_encode_loop_test_hooks_t hooks;
    hooks.before_image_wait = [&](bool has_source, std::chrono::nanoseconds wait) {
      if (!has_source || wait < 10s) {
        return;
      }
      // The loop has already polled its request mail. First wake it without work, then
      // deliver a real request in the same race window on its next idle wait.
      if (++idle_waits == 1) {
        config.encode_wake->wake();
      } else if (idle_waits == 2) {
        idr->raise(true);
        config.encode_wake->wake();
      }
    };
    const auto captured = clock_t::now();
    first->frame_timestamp = first->content_timestamp = captured;
    images->raise(first);

    safe::event_t<bool> returned;
    std::exception_ptr loop_error;
    video::detail::native_encode_loop_test_result_t result;
    std::jthread encoder([&](std::stop_token stop) {
      std::stop_callback stop_loop(stop, [&] { images->stop(); });
      try {
        result = video::detail::run_native_encode_loop_for_test(display, mail, images, config, packets, hooks);
      } catch (...) {
        loop_error = std::current_exception();
      }
      packets->stop();
      returned.raise(true);
    });

    const auto initial = packets->pop(3s);
    ASSERT_TRUE(initial);
    const auto recovery = packets->pop(3s);
    ASSERT_TRUE(recovery);
    EXPECT_TRUE(recovery->is_idr());
    EXPECT_EQ(recovery->frame_index(), initial->frame_index() + 1);
    EXPECT_EQ(recovery->content_timestamp, captured);
    shutdown->raise(true);
    config.encode_wake->wake();
    ASSERT_TRUE(returned.pop(3s));
    encoder.join();
    EXPECT_FALSE(loop_error);
    EXPECT_TRUE(result.session_created);
    EXPECT_GE(idle_waits, 2u);
  }

  // Capture the actual pre-encode SBS raster once per setting. This blocking
  // staging read is confined to the test callback, outside any latency benchmark.
  struct setting_pixels_t {
    using event_t = platf::dxgi::converter_test_observer::event_t;
    using event_e = platf::dxgi::converter_test_observer::event_e;
    std::array<stereo_depth::setting_t, 5> settings {{
      {5.f, 0.f}, {8.f, 0.f}, {5.f, 1.7f}, {2.5f, 0.f}, {5.f, 0.f},
    }};
    static constexpr stereo_depth::setting_t last_of_drag {6.5f, .5f};
    std::atomic<unsigned> count {0};
    std::array<std::array<std::uint64_t, 2>, 5> eyes {};
    std::array<std::uint64_t, 5> frames {};
    // The last picture is back at the first setting: how far both eyes are from the first picture, as
    // the mean difference in codes and as the share of pixels that differ by more than 8.
    std::vector<std::uint32_t> first_picture;
    std::array<double, 2> mean_difference {}, changed_share {};
    unsigned flat = 0;
    std::atomic<bool> dragging {false}, settled {false};
    unsigned drag_draws = 0;

    static void record(void *user, const event_t &event) noexcept {
      auto &s = *static_cast<setting_pixels_t *>(user);
      const auto index = s.count.load();
      if (event.kind != event_e::convert_end) return;
      if (index == s.settings.size()) {
        if (s.dragging && !s.settled) {
          if (event.flat || !event.packed_texture) {
            ++s.flat;
          } else {
            ++s.drag_draws;
            if (event.depth_setting == last_of_drag) s.settled = true;
          }
        }
        return;
      }
      if (event.flat && index) ++s.flat;
      if (event.flat || !event.packed_texture || event.depth_setting != s.settings[index]) return;
      using Microsoft::WRL::ComPtr;
      ComPtr<ID3D11Device> device;
      ComPtr<ID3D11DeviceContext> context;
      event.packed_texture->GetDevice(&device);
      device->GetImmediateContext(&context);
      D3D11_TEXTURE2D_DESC desc {};
      event.packed_texture->GetDesc(&desc);
      if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.Width != 2560 || desc.Height != 720) return;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = desc.MiscFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return;
      context->CopyResource(staging.Get(), event.packed_texture);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return;
      if (!index) s.first_picture.resize(std::size_t {desc.Width} * desc.Height);
      for (unsigned eye = 0; eye < 2; ++eye) {
        std::uint64_t hash = 14695981039346656037ull;
        unsigned lit = 0;
        double difference = 0.0, changed = 0.0;
        for (UINT y = 0; y < desc.Height; ++y) {
          const auto *row = reinterpret_cast<const std::uint32_t *>(
            static_cast<const std::byte *>(mapped.pData) + y * mapped.RowPitch) + eye * desc.Width / 2;
          for (UINT x = 0; x < desc.Width / 2; ++x) {
            const auto rgb = row[x] & 0xffffffu;
            lit += (rgb & 0xf0f0f0u) != 0;
            hash = (hash ^ rgb) * 1099511628211ull;
            auto &first = s.first_picture[(std::size_t {eye} * desc.Height + y) * (desc.Width / 2) + x];
            if (!index) first = rgb;
            int most = 0;
            for (const unsigned shift : {0u, 8u, 16u}) {
              const int away = std::abs(int(rgb >> shift & 255u) - int(first >> shift & 255u));
              difference += away;
              most = std::max(most, away);
            }
            changed += most > 8;
          }
        }
        s.mean_difference[eye] = difference / (3.0 * desc.Width / 2 * desc.Height);
        s.changed_share[eye] = changed / (0.5 * desc.Width * desc.Height);
        s.eyes[index][eye] = lit > desc.Width * desc.Height / 200 ? hash : 0;
      }
      context->Unmap(staging.Get(), 0);
      s.frames[index] = event.model_frame;
      ++s.count;
    }
  };

  void run_retained_setting_changes(const bool keeps_depth) {
    const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
    if (!enabled || std::string_view {enabled} != "1") {
      GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
    }

    const auto adapter = nvidia_adapter();
    ASSERT_TRUE(adapter);
    const bool previous_diagnostics = config::sunshine.diagnostics_enabled;
    const auto restore_diagnostics = util::fail_guard([previous_diagnostics] {
      config::sunshine.diagnostics_enabled = previous_diagnostics;
    });
    config::sunshine.diagnostics_enabled = true;
    constexpr unsigned width = 1280, height = 720;
    setting_pixels_t output;
    fixture::native_pacing_fixture_t binding;
    binding.converter_observer = {&output, setting_pixels_t::record};
    auto display = fixture::make_native_pacing_display(*adapter, width, height, binding);
    // This synthetic display bypasses the normal capture initialization.
    display->set_client_frame_rate(90, 9000);
    auto mail = std::make_shared<safe::mail_raw_t>();
    auto images = std::make_shared<video::img_event_t::element_type>();
    auto packets = std::make_shared<video::packet_queue_t::element_type>();
    auto shutdown = mail->event<bool>(mail::shutdown);
    auto depth_status = mail->event<int>(mail::sbs_depth_status);
    auto telemetry = mail->event<video::sbs_telemetry_snapshot_t>(mail::sbs_telemetry);
    auto subscription = std::make_shared<video::sbs_telemetry_subscription_t>();
    subscription->update(true, true, 50);

    video::config_t config {};
    config.width = 2 * width;
    config.height = height;
    config.framerate = 90;
    config.framerateX100 = 9000;
    config.encodingFramerate = 90000;
    config.bitrate = 20000;
    config.slicesPerFrame = 1;
    config.numRefFrames = 1;
    config.encoderCscMode = 2;
    config.videoFormat = 1;  // HEVC
    config.sbs_mode = video::SBS_AI;
    config.sbs_depth_status_event = depth_status;
    config.sbs_depth_pipeline_ready_event = std::make_shared<safe::event_t<bool>>();
    config.sbs_telemetry_event = telemetry;
    config.sbs_telemetry_subscription = subscription;
    config.sbs_telemetry_generation = 1;
    config.stream_gamma_state = std::make_shared<video::stream_gamma_publisher_t>();
    config.encode_wake = std::make_shared<video::encode_wake_t>();
    const auto depth = std::make_shared<stereo_depth::live_t>();
    config.sbs_config.live_depth = depth;
    depth->store(output.settings[0]);

    // Two visibly distinct shared images stay alive until their native encode ownership ends.
    std::vector<std::uint32_t> pixels(std::size_t(width) * height);
    for (unsigned y = 0; y < height; ++y) {
      for (unsigned x = 0; x < width; ++x) {
        pixels[std::size_t(y) * width + x] =
          (x / 64 + y / 48) % 2 ? 0xff3853a0u : 0xffa48b45u;
      }
    }
    if (const auto *path = std::getenv("APOLLO_SETTING_720P_BGRA")) {
      std::ifstream file(path, std::ios::binary);
      ASSERT_TRUE(file.read(reinterpret_cast<char *>(pixels.data()), pixels.size() * 4));
    }
    auto first = fixture::upload_native_pacing_image(*display, pixels);
    for (auto &pixel : pixels) {
      pixel ^= 0x00569662u;
    }
    auto second = fixture::upload_native_pacing_image(*display, pixels);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    if (keeps_depth) {
      auto history = std::make_shared<platf::dxgi::detail::ddup_damage_history_t>();
      static_cast<platf::dxgi::img_d3d_t &>(*first).ddup_damage = history->commit({true, {}});
      static_cast<platf::dxgi::img_d3d_t &>(*second).ddup_damage =
        history->commit({true, {{0, 0, width, height}}});
    }

    models::live_model_preparation_t preparation(video::host_sbs_v2_depth_model(), {});
    video::detail::native_encode_loop_test_result_t result;
    std::exception_ptr loop_error;
    {
      std::jthread encoder([&](std::stop_token stop) {
        std::stop_callback stop_loop(stop, [&]() {
          shutdown->raise(true);
          images->wake();
        });
        try {
          result = video::detail::run_native_encode_loop_for_test(display, mail, images, config, packets);
        } catch (...) {
          loop_error = std::current_exception();
        }
        packets->stop();
      });
      auto captured = clock_t::now();
      first->frame_timestamp = first->content_timestamp = captured;
      images->raise(first);

      std::int64_t last_index = 0;
      const auto next_packet = [&]() -> video::packet_t {
        auto next = packets->pop(100ms);
        if (!next) {
          return {};
        }
        EXPECT_GT(next->data_size(), 0u);
        EXPECT_GT(next->frame_index(), last_index);
        last_index = next->frame_index();
        return next;
      };
      bool retained_source_published_depth = false;
      const auto preparation_limit = clock_t::now() + 30s;
      while (packets->running() && clock_t::now() < preparation_limit) {
        const auto packet = next_packet();
        const auto pipeline_status = depth_status->view(0ms);
        if (packet && packet->content_timestamp == captured && packet->processing_started &&
            pipeline_status && *pipeline_status == 2 && output.count.load() == 1) {
          retained_source_published_depth = true;
          break;
        }
      }
      EXPECT_TRUE(retained_source_published_depth);

      // First more in front, then a far end behind the screen, then less of both.
      // No new capture, source timestamp or damaged pixels.
      ASSERT_EQ(output.count.load(), 1u);
      for (unsigned i = 1; i < output.settings.size(); ++i) {
        const auto setting = output.settings[i];
        if (!retained_source_published_depth) {
          break;
        }
        depth->store(setting);
        config.encode_wake->wake();
        const auto deadline = clock_t::now() + 3s;
        bool updated = false;
        while (packets->running() && clock_t::now() < deadline) {
          const auto packet = next_packet();
          if (packet && packet->content_timestamp == captured && output.count.load() == i + 1) {
            updated = true;
            break;
          }
        }
        EXPECT_TRUE(updated) << "Retained frame did not refresh for " << setting.front
                             << " in front, " << setting.behind << " behind";
        if (!updated) break;
      }

      if (keeps_depth && output.count.load() == output.settings.size()) {
        // Do not wait for each change. Let admission coalesce them while the
        // encoder is busy and require the final setting to arrive.
        output.dragging = true;
        std::jthread drag([&] {
          for (int i = 0; i < 32; ++i) {
            depth->store({2.f + (i % 9) * .5f, (i % 7) * .25f});
            config.encode_wake->wake();
            std::this_thread::sleep_for(11ms);
          }
          depth->store(setting_pixels_t::last_of_drag);
          config.encode_wake->wake();
        });
        const auto limit = clock_t::now() + 3s;
        bool delivered = false;
        while (packets->running() && clock_t::now() < limit) {
          const auto packet = next_packet();
          if (output.settled && packet && packet->content_timestamp == captured &&
              !packet->encoder_input_retained) {
            delivered = true;
            break;
          }
        }
        output.dragging = false;
        EXPECT_TRUE(delivered);
      }

      captured = clock_t::now();
      second->frame_timestamp = second->content_timestamp = captured;
      images->raise(second);
      video::packet_t matched;
      const auto packet_limit = captured + 2s;
      while (packets->running() && clock_t::now() < packet_limit) {
        auto packet = next_packet();
        if (packet && packet->content_timestamp == captured) {
          matched = std::move(packet);
          break;
        }
      }
      EXPECT_TRUE(matched);
      if (matched) {
        EXPECT_TRUE(matched->processing_started);
        EXPECT_GE(matched->encoded_timestamp, captured);
        std::cout << "Live Host SBS native packet frame=" << matched->frame_index()
                  << " bytes=" << matched->data_size()
                  << " capture_to_packet_us="
                  << std::chrono::duration_cast<std::chrono::microseconds>(
                       matched->encoded_timestamp - captured
                     ).count() << '\n';
      }
      encoder.request_stop();
    }
    if (loop_error) {
      std::rethrow_exception(loop_error);
    }
    EXPECT_TRUE(result.session_created);
    EXPECT_EQ(result.pipeline_depth, 2u);
    EXPECT_GT(result.next_frame_nr, 2);
    ASSERT_EQ(output.count.load(), output.settings.size());
    EXPECT_EQ(output.flat, 0u);
    if (keeps_depth) {
      EXPECT_GT(output.drag_draws, 1u);
      std::cout << "Continuous drag of the depth setting: " << output.drag_draws << " stereo draws, "
                << output.flat << " flat, settled=" << output.settled.load() << '\n';
    }
    for (unsigned eye = 0; eye < 2; ++eye) {
      for (unsigned i = 0; i < output.eyes.size(); ++i) {
        EXPECT_NE(output.eyes[i][eye], 0u) << "Dark eye " << eye << " change " << i;
        if (i) {
          EXPECT_NE(output.eyes[i][eye], output.eyes[i - 1][eye]) << "Unchanged eye " << eye << " change " << i;
        }
      }
      if (keeps_depth) {
        // The warp goes on from its last answer, so the way back ends next to the first picture, not on it.
        EXPECT_LT(output.mean_difference[eye], 1.0);
        EXPECT_LT(output.changed_share[eye], 0.02);
        std::cout << "Back at the first setting: eye " << eye << " mean difference " << output.mean_difference[eye]
                  << " codes, " << 100.0 * output.changed_share[eye] << " % of the pixels by more than 8\n";
      }
    }
    // A picture that is known to be unchanged keeps its depth and only gets new fields.
    logging::log_flush();
    std::ifstream log("test_sunshine.log");
    ASSERT_TRUE(log);
    const std::string records((std::istreambuf_iterator<char>(log)), {});
    for (unsigned i = 1; i < output.settings.size(); ++i) {
      EXPECT_GT(output.frames[i], output.frames[i - 1]);
      std::ostringstream expected;
      expected << "Host SBS depth is " << output.settings[i].front << " in front, " << output.settings[i].behind
               << " behind from frame " << output.frames[i]
               << (keeps_depth ? "; depth=GPU decision, remap on reuse." : "; depth=force infer.") << " matte=off";
      EXPECT_NE(records.find(expected.str()), std::string::npos) << expected.str();
      std::cout << expected.str() << " left=" << output.eyes[i][0] << " right=" << output.eyes[i][1] << '\n';
    }
  }

  TEST(LiveHostSbsPacingGpuTest, RetainedSourceReachesNativePacketsAfterModelReadiness) {
    run_retained_setting_changes(false);
  }

  TEST(LiveHostSbsPacingGpuTest, RetainedDdupPictureKeepsItsDepthForANewSetting) {
    run_retained_setting_changes(true);
  }

  enum class edit_wake_e { on_capture, before_capture, before_video_capture };

  // The diagnostic draw uses the completed frame's fields and b2. Read one
  // sample after all timed phases so neither staging nor Map affects pacing.
  struct video_projection_t {
    models::depth_source_rect_t rect {};
    UINT width = 0, height = 0;
    models::host_sbs_v2_geometry_t geometry {};
    std::array<std::uint64_t, 2> exterior {};
    std::uint64_t interior = 0;
    std::atomic<bool> requested {false}, sampled {false};
    bool read_ok = false;

    bool read(ID3D11Buffer *constants, ID3D11ShaderResourceView *mask) noexcept {
      if (!constants || !mask) return false;
      namespace staging = platf::sbs_debug::detail;
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
      constants->GetDevice(&device);
      device->GetImmediateContext(&context);
      staging::staged_buffer buffer;
      staging::staged_texture pixels;
      if (!staging::stage_exact_constants(device.Get(), context.Get(), constants, sizeof(geometry), buffer) ||
          !staging::stage_texture(device.Get(), context.Get(), mask, pixels) ||
          pixels.desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
          pixels.desc.Width != 2 * width || pixels.desc.Height != height) return false;
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context->Map(buffer.resource.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
      std::memcpy(&geometry, mapped.pData, sizeof(geometry));
      context->Unmap(buffer.resource.Get(), 0);
      if (FAILED(context->Map(pixels.resource.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
      for (UINT y = 0; y < height; ++y) {
        const auto *row = static_cast<const std::uint8_t *>(mapped.pData) + y * mapped.RowPitch;
        for (UINT eye = 0; eye < 2; ++eye) {
          for (UINT x = 0; x < width; ++x) {
            const bool inside = x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
            (inside ? interior : exterior[eye]) += row[4 * (eye * width + x)];  // Blue is projected area.
          }
        }
      }
      context->Unmap(pixels.resource.Get(), 0);
      return true;
    }
  };

  // Drive the real capture-to-HEVC path without a connected headset or desktop capture.
  void run_focus_replay(const char *dump_root = nullptr, const stereo_depth::setting_t setting = {}, bool drag = false,
                        edit_wake_e edits = edit_wake_e::on_capture, models::depth_source_rect_t video_rect = {}) {
    const auto *stage_log = std::getenv("APOLLO_FOCUS_PERF_JSON");
    const bool prior_perf = sbs_perf::enabled();
    const auto restore_perf = util::fail_guard([&]() {
      if (stage_log) sbs_perf::set_enabled(prior_perf);
    });
    if (stage_log) sbs_perf::set_enabled(true);
    const char *scrgb = std::getenv("APOLLO_FOCUS_4K_SCRGB");
    const char *uhd_path = scrgb ? scrgb : std::getenv("APOLLO_FOCUS_4K_BGRA");
    const char *path = uhd_path ? uhd_path : std::getenv("APOLLO_FOCUS_BGRA");
    if (!path) GTEST_SKIP() << "Set APOLLO_FOCUS_BGRA to 24 frames of 1080p BGRA";
    const auto adapter = nvidia_adapter();
    ASSERT_TRUE(adapter);
    const bool previous_diagnostics = config::sunshine.diagnostics_enabled;
    const auto restore_diagnostics = util::fail_guard([previous_diagnostics] {
      config::sunshine.diagnostics_enabled = previous_diagnostics;
    });
    config::sunshine.diagnostics_enabled = true;
    const unsigned width = uhd_path ? 3840u : 1920u;
    const unsigned height = uhd_path ? 2160u : 1080u;
    fixture::native_pacing_fixture_t probe {};
    probe.scrgb = scrgb != nullptr;
    probe.video_rect = video_rect;
    const bool crop = video_rect.valid();
    if (crop && !uhd_path) GTEST_SKIP() << "Set APOLLO_FOCUS_4K_SCRGB or APOLLO_FOCUS_4K_BGRA for the 4K video crop";
    // Count actual changes at conversion, independently of encoder timestamps.
    // No staging readback on this timing path.
    constexpr unsigned warm = 36, count = 180;
    static constexpr stereo_depth::setting_t last_of_drag {4.9f, 3.1f};
    struct drag_observer_t {
      std::mutex mutex;
      unsigned repeats = 0, longest_repeat = 0, applied = 0;
      struct request_t {
        stereo_depth::setting_t setting;
        clock_t::time_point at;
      };
      std::array<request_t, count / 2> requests {};
      std::array<double, count / 2> delay_ms {};
      unsigned issued = 0, next = 0;
      std::atomic<unsigned> changes {0}, flat {0}, timeouts {0};
      std::atomic<bool> measuring {false}, settled {false};
      stereo_depth::setting_t drawn {};  // Only written on the converter thread.
      unsigned pictures = 0, missing_picture = 0;
      video_projection_t projection;
    } observer;
    if (crop) {
      observer.projection.rect = video_rect;
      observer.projection.width = width;
      observer.projection.height = height;
      probe.sample_video_projection = [](void *state, bool visible) noexcept {
        auto &s = *static_cast<drag_observer_t *>(state);
        std::lock_guard lock(s.mutex);
        if (s.measuring) {
          ++s.pictures;
          if (!visible) ++s.missing_picture;
        }
        return s.projection.requested.exchange(false);
      };
      probe.record_video_projection = [](void *state, ID3D11Buffer *constants, ID3D11ShaderResourceView *mask) noexcept {
        auto &sample = static_cast<drag_observer_t *>(state)->projection;
        sample.read_ok = sample.read(constants, mask);
        sample.sampled = true;
      };
    }
    if (drag || crop) {
      probe.converter_observer = {&observer, [](void *state, const setting_pixels_t::event_t &e) noexcept {
        auto &s = *static_cast<drag_observer_t *>(state);
        if (!s.measuring || (e.kind != setting_pixels_t::event_e::convert_end &&
                             e.kind != setting_pixels_t::event_e::packed_repeat)) return;
        std::lock_guard lock(s.mutex);
        if (!s.measuring) return;
        if (e.kind == setting_pixels_t::event_e::packed_repeat) {
          s.longest_repeat = std::max(s.longest_repeat, ++s.repeats);
          return;
        }
        s.repeats = 0;
        if (e.flat) {
          ++s.flat;
          return;
        }
        if (s.drawn != e.depth_setting) {
          ++s.changes;
          // Match only new conversions to outstanding requests. A newer
          // conversion supersedes any older updates coalesced by the host.
          for (unsigned i = s.next; i < s.issued; ++i) {
            const auto &request = s.requests[i];
            if (request.setting != e.depth_setting) continue;
            s.delay_ms[s.applied++] = std::chrono::duration<double, std::milli>(clock_t::now() - request.at).count();
            s.next = i + 1;
            break;
          }
        }
        s.drawn = e.depth_setting;
        s.settled = e.depth_setting == last_of_drag;
      }};
      probe.record_poll = [](void *state, const fixture::native_pacing_poll_t &p) noexcept {
        auto &s = *static_cast<drag_observer_t *>(state);
        if (p.timed_out && s.measuring) ++s.timeouts;
      };
    }
    // APOLLO_FOCUS_TEXT=1 also protects the text of the clip.
    if (crop || dump_root || std::getenv("APOLLO_FOCUS_TEXT")) probe.text_context = {width, height, 0x464f435553ull, true};
    auto display = fixture::make_native_pacing_display(*adapter, width, height, probe);
    ASSERT_TRUE(display);
    display->set_client_frame_rate(90, 9000);
    auto mail = std::make_shared<safe::mail_raw_t>();
    auto images = std::make_shared<video::img_event_t::element_type>();
    auto packets = std::make_shared<video::packet_queue_t::element_type>();
    auto shutdown = mail->event<bool>(mail::shutdown);
    auto depth_status = mail->event<int>(mail::sbs_depth_status);
    auto telemetry = mail->event<video::sbs_telemetry_snapshot_t>(mail::sbs_telemetry);
    auto subscription = std::make_shared<video::sbs_telemetry_subscription_t>();
    subscription->update(true, true, 50);

    video::config_t config {};
    config.width = 2 * width;
    config.height = height;
    config.framerate = 90;
    config.framerateX100 = 9000;
    config.encodingFramerate = 90000;
    config.bitrate = uhd_path ? 166170 : 80000;
    config.dynamicRange = scrgb ? 1 : 0;
    config.slicesPerFrame = 1;
    config.numRefFrames = 1;
    config.encoderCscMode = 2;
    config.videoFormat = 1;  // HEVC
    config.sbs_mode = video::SBS_AI;
    config.sbs_depth_status_event = depth_status;
    config.sbs_depth_pipeline_ready_event = std::make_shared<safe::event_t<bool>>();
    config.sbs_telemetry_event = telemetry;
    config.sbs_telemetry_subscription = subscription;
    config.sbs_telemetry_generation = 1;
    config.stream_gamma_state = std::make_shared<video::stream_gamma_publisher_t>();
    config.encode_wake = std::make_shared<video::encode_wake_t>();
    const auto depth = std::make_shared<stereo_depth::live_t>();
    config.sbs_config.live_depth = depth;
    depth->store(setting);

    auto focus = std::make_shared<config::focus_control_t>();
    config.sbs_config.live_focus = focus;
    if (dump_root) config.sbs_debug_dump_pending = std::make_shared<std::atomic<bool>>(false);
    std::ifstream video_file(path, std::ios::binary);
    std::vector<std::uint32_t> pixels(width * height * (scrgb ? 2u : 1u));
    std::array<std::shared_ptr<platf::img_t>, 24> frames;
    for (auto &image : frames) {
      ASSERT_TRUE(video_file.read(reinterpret_cast<char *>(pixels.data()), pixels.size() * 4));
      image = fixture::upload_native_pacing_image(*display, pixels);
      ASSERT_TRUE(image);
    }
    std::ofstream capture;
    if (auto *out = std::getenv("APOLLO_FOCUS_HEVC")) capture.open(out, std::ios::binary);
    std::size_t index = 0;
    const auto read_packet = [&](auto timeout) {
      auto packet = packets->pop(timeout);
      if (packet) {
        if (capture.is_open()) capture.write(reinterpret_cast<char *>(packet->data()), packet->data_size());
        ++index;
      }
      return packet;
    };
    models::live_model_preparation_t preparation(video::host_sbs_v2_depth_model(), {});
    video::detail::native_encode_loop_test_result_t result;
    std::exception_ptr loop_error;
    {
      std::jthread encoder([&](std::stop_token stop) {
        std::stop_callback stop_loop(stop, [&]() {
          shutdown->raise(true);
          images->wake();
        });
        try {
          result = video::detail::run_native_encode_loop_for_test(display, mail, images, config, packets);
        } catch (...) {
          loop_error = std::current_exception();
        }
        packets->stop();
      });
      frames[0]->frame_timestamp = frames[0]->content_timestamp = clock_t::now();
      images->raise(frames[0]);
      const auto deadline = clock_t::now() + 30s;
      bool ready = false;
      // A still picture is converted only once, so pictures keep coming until the depth is ready. The
      // first frame is the last of them, because the timed pictures start with the second one.
      unsigned shown = 0;
      std::optional<clock_t::time_point> last_packet;
      clock_t::duration longest_gap {};
      while (packets->running() && clock_t::now() < deadline) {
        const auto packet = read_packet(20ms);
        if (packet) {
          const auto received = clock_t::now();
          if (last_packet) longest_gap = std::max(longest_gap, received - *last_packet);
          last_packet = received;
        }
        const auto sample = telemetry->view(0ms);
        if (!shown && packet && sample && sample->status == video::sbs_telemetry_sample_status_e::ready &&
            sample->sampled_frame_id > 0 && sample->depth_width > 0) {
          if (crop) {
            const auto plan = models::plan_host_sbs_v2_adaptive_video_region(video_rect, width, height);
            ASSERT_TRUE(plan);
            const auto field = models::host_sbs_convex2x_field_shape(plan->tensor_shape);
            ASSERT_TRUE(field);
            EXPECT_EQ(sample->depth_width, field->width);
            EXPECT_EQ(sample->depth_height, field->height);
          }
          ready = true;
          break;
        }
        const unsigned next = shown ? 0 : frames.size() / 2;
        if (frames[next].use_count() == 1) {
          frames[next]->frame_timestamp = frames[next]->content_timestamp = clock_t::now();
          images->raise(frames[next]);
          shown = next;
        }
      }
      ASSERT_TRUE(ready);
      // Include the handoff from flat to stereo. Waiting only for a ready
      // estimator before measuring misses a blocking Focus engine load.
      std::cout << "FocusStartup packets=" << index << " longest_gap_ms="
                << std::chrono::duration<double, std::milli>(longest_gap).count() << std::endl;
      ::testing::Test::RecordProperty("startup_gap_us",
        std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(longest_gap).count()));
      // An explicit dump deliberately incurs staging work. Keep it out of timed samples.
      if (dump_root) {
        focus->requested.store(true);
        std::filesystem::path captured;
        bool requested = false;
        const auto end = clock_t::now() + 30s;
        for (unsigned i = 1; captured.empty() && clock_t::now() < end && packets->running(); ++i) {
          auto &image = frames[i % frames.size()];
          if (image.use_count() == 1) {
            image->frame_timestamp = image->content_timestamp = clock_t::now();
            images->raise(image);
          }
          read_packet(50ms);
          if (!requested && i > 90 && std::uint8_t(focus->observation.load()) == config::focus_control_t::applied) {
            config.sbs_debug_dump_pending->store(true);
            requested = true;
          }
          if (requested && i % 10 == 0) {
            for (const auto &entry : std::filesystem::directory_iterator(dump_root)) {
              if (entry.path().filename().string().starts_with("dump_") &&
                  std::filesystem::exists(entry.path() / "dump_manifest.json")) captured = entry.path();
            }
          }
          std::this_thread::sleep_for(5ms);
        }
        ASSERT_TRUE(requested);
        ASSERT_FALSE(captured.empty());
        const auto evidence = nlohmann::json::parse(std::ifstream(captured / "actual_draw_evidence.json"));
        EXPECT_EQ(evidence.at("program"), "focus-v2");
        EXPECT_TRUE(evidence.at("focus").at("applied").get<bool>());
        EXPECT_TRUE(evidence.at("focus").at("counts").is_object());
        constexpr auto constants = "actual_geometry_constants.u32";
        EXPECT_EQ(evidence.at("artifacts").at(constants).at("byte_count"), sizeof(models::host_sbs_v2_geometry_t));
        EXPECT_EQ(std::filesystem::file_size(captured / constants), sizeof(models::host_sbs_v2_geometry_t));
        EXPECT_TRUE(std::filesystem::is_regular_file(captured / "sbs.png"));
        EXPECT_TRUE(std::filesystem::is_regular_file(captured / "focus_text.png"));
        std::cout << "Focus dump " << captured << " " << evidence.at("focus").dump() << std::endl;
      }
      for (bool enabled : {false, true, false}) {
        if (dump_root) break;
        if (stage_log && enabled) sbs_perf::reset();
        focus->requested.store(enabled);
        std::vector<clock_t::time_point> sent;
        std::vector<double> latencies;
        const auto consume = [&](auto timeout) {
          auto packet = read_packet(timeout);
          if (!packet) return false;
          if (packet->content_timestamp) {
            const auto it = std::find(sent.begin(), sent.end(), *packet->content_timestamp);
            if (it != sent.end()) {
              latencies.push_back(std::chrono::duration<double, std::milli>(packet->encoded_timestamp - *it).count());
              *it = {};
            }
          }
          return true;
        };
        double peak_late_ms = 0;
        // Each part starts at a new phase. After a pause the encode loop takes that phase over, instead
        // of holding every picture until the time that the old one gives it.
        std::this_thread::sleep_for(50ms);
        const auto epoch = clock_t::now();
        for (unsigned i = 0; i < warm + count; ++i) {
          // A 60 fps player on a 90 Hz display produces alternating one- and
          // two-refresh gaps. Drive the same 180 distinct source timestamps.
          const auto refresh = edits == edit_wake_e::before_video_capture ? i + i / 2 : i;
          const auto due = epoch + std::chrono::nanoseconds(1000000000LL * refresh / 90);
          while (consume(0ms)) {}
          // This test producer substitutes for a hardware capture clock. Windows sleep
          // granularity can deliver two images back-to-back at a nominal 90 Hz.
          // A live slider packet wakes the encoder independently of the image event.
          // Sweep the last four milliseconds before the next image, when the previous
          // conversion has usually finished and a retained conversion would compete.
          const bool wake = edits != edit_wake_e::on_capture && i >= warm && i % 2 == 0;
          const auto advance = wake ? std::chrono::microseconds {500 + 500 * ((i / 2) % 8)} : 0us;
          while (clock_t::now() < due - advance) YieldProcessor();
          auto &image = frames[(i + 1) % frames.size()];
          ASSERT_EQ(image.use_count(), 1);
          if ((drag || crop) && i == warm) {
            std::lock_guard lock(observer.mutex);
            observer.repeats = observer.longest_repeat = observer.applied = 0;
            observer.pictures = observer.missing_picture = 0;
            observer.issued = observer.next = 0;
            observer.changes = 0;
            observer.flat = 0;
            observer.timeouts = 0;
            observer.settled = false;
            observer.measuring = true;
          }
          if (drag && i >= warm && i % 2 == 0) {
            const int step = ((i - warm) / 2) % 40;
            const int pos = step <= 20 ? step : 40 - step;
            // In front runs over its whole range while Behind follows more slowly.
            const auto update = i >= warm + count - 8 ? last_of_drag :
                                                        stereo_depth::setting_t {pos * .24f, (i - warm) / 40 * .7f};
            std::lock_guard lock(observer.mutex);
            const auto at = clock_t::now();
            depth->store(update);
            observer.requests[observer.issued++] = {depth->load(), at};
          }
          if (wake) {
            config.encode_wake->wake();
            while (clock_t::now() < due) YieldProcessor();
          }
          const auto now = clock_t::now();
          image->frame_timestamp = image->content_timestamp = now;
          if (i >= warm) {
            sent.push_back(now);
            peak_late_ms = std::max(peak_late_ms, std::chrono::duration<double, std::milli>(now - due).count());
          }
          images->raise(image);
        }
        const auto limit = clock_t::now() + 100ms;
        while (clock_t::now() < limit && latencies.size() < count) consume(5ms);
        if (crop) {
          std::lock_guard lock(observer.mutex);
          observer.measuring = false;
          std::cout << "WideVideo focus=" << enabled << " flat=" << observer.flat.load()
                    << " picture_draws=" << observer.pictures << " missing_picture=" << observer.missing_picture
                    << " timeouts=" << observer.timeouts.load()
                    << " longest_repeat=" << observer.longest_repeat << std::endl;
          EXPECT_GT(observer.pictures, 0u);
          EXPECT_EQ(observer.missing_picture, 0u);
          EXPECT_EQ(observer.flat.load(), 0u);
          EXPECT_EQ(observer.timeouts.load(), 0u);
        }
        if (drag) {
          std::lock_guard lock(observer.mutex);
          observer.measuring = false;
          auto &delay = observer.delay_ms;
          std::sort(delay.begin(), delay.begin() + observer.applied);
          const double p95 = delay[observer.applied * 95 / 100];
          std::cout << "Setting90 focus=" << enabled << " changes=" << observer.changes.load()
                    << " flat=" << observer.flat.load() << " timeouts=" << observer.timeouts.load()
                    << " longest_repeat=" << observer.longest_repeat << " applied=" << observer.applied
                    << " setting_to_convert_p95_ms=" << p95
                    << " settled=" << observer.settled.load() << std::endl;
          EXPECT_TRUE(observer.settled);
          EXPECT_EQ(observer.flat.load(), 0u);
          EXPECT_EQ(observer.timeouts.load(), 0u);
          EXPECT_LE(observer.longest_repeat, 1u);
          EXPECT_GE(observer.applied, 75u);
          EXPECT_LT(p95, 2000.0 / 90.0);
          // 86 moving pairs and one final hold. Allow coalescing, but a
          // regression to one update per three frames should fail this test.
          EXPECT_GE(observer.changes.load(), 75u);
        }
        if (stage_log && enabled) {
          EXPECT_TRUE(sbs_perf::dump_json(stage_log));
        }
        EXPECT_EQ(latencies.size(), count) << "Lost unique timestamps with Focus " << enabled;
        EXPECT_EQ(std::uint8_t(focus->observation.load()),
                  enabled ? config::focus_control_t::applied : config::focus_control_t::off);
        ASSERT_FALSE(latencies.empty());
        std::sort(latencies.begin(), latencies.end());
        auto q = [&](unsigned pct) { return latencies[latencies.size() * pct / 100]; };
        // Pipelined encoding may span two periods even at full throughput.
        EXPECT_LT(q(95), 2000.0 / 90.0);
        std::cout << "FocusHEVC enabled=" << enabled << " input=" << width << "x" << height
                  << " hdr=" << probe.scrgb << " packet_end=" << index
                  << " peak_source_late_ms=" << peak_late_ms
                  << " unique=" << latencies.size() << "/" << count
                  << " p50=" << q(50) << " p95=" << q(95) << " p99=" << q(99)
                  << " max=" << latencies.back() << " ms" << std::endl;
      }
      if (crop) {
        auto &sample = observer.projection;
        sample.requested = true;
        const auto end = clock_t::now() + 30s;
        for (unsigned i = 1; !sample.sampled && clock_t::now() < end && packets->running(); ++i) {
          auto &image = frames[i % frames.size()];
          if (image.use_count() == 1) {
            image->frame_timestamp = image->content_timestamp = clock_t::now();
            images->raise(image);
          }
          read_packet(20ms);
        }
        ASSERT_TRUE(sample.sampled);
        ASSERT_TRUE(sample.read_ok);
        const auto &g = sample.geometry;
        ASSERT_EQ(g.video_roi_active, 1.0f);
        ASSERT_LT(g.picture_left, g.picture_right);
        ASSERT_LT(g.picture_top, g.picture_bottom);
        EXPECT_FLOAT_EQ(g.picture_left, float(video_rect.left) / width);
        EXPECT_FLOAT_EQ(g.picture_top, float(video_rect.top) / height);
        EXPECT_FLOAT_EQ(g.picture_right, float(video_rect.right) / width);
        EXPECT_FLOAT_EQ(g.picture_bottom, float(video_rect.bottom) / height);
        const auto plan = models::plan_host_sbs_v2_adaptive_video_region(video_rect, width, height);
        ASSERT_TRUE(plan);
        const auto content = models::host_sbs_convex2x_content_rect(plan->tensor_content, plan->tensor_shape);
        ASSERT_TRUE(content);
        EXPECT_EQ(g.tensor_content_left, content->left);
        EXPECT_EQ(g.tensor_content_top, content->top);
        EXPECT_EQ(g.tensor_content_right, content->right);
        EXPECT_EQ(g.tensor_content_bottom, content->bottom);
        EXPECT_EQ(sample.interior, 0u);
        EXPECT_GT(sample.exterior[0] + sample.exterior[1], 0u);
        std::cout << "WideVideo projected exterior area in pixels left=" << sample.exterior[0] / 255.0
                  << " right=" << sample.exterior[1] / 255.0 << std::endl;
      }
      encoder.request_stop();
    }
    if (loop_error) std::rethrow_exception(loop_error);
    EXPECT_TRUE(result.session_created);
  }

  TEST(LiveHostSbsPacingGpuTest, FocusReplayToHevcAt90Hz) {
    run_focus_replay();
  }

  TEST(LiveHostSbsPacingGpuTest, FullDepthWithFocusOffAndOnAt90Hz) {
    run_focus_replay(nullptr, {8.f, 0.f});
  }

  TEST(LiveHostSbsPacingGpuTest, MovingDepthSettingWithFocusAt90Hz) {
    run_focus_replay(nullptr, {}, true);
  }

  TEST(LiveHostSbsPacingGpuTest, LiveDepthWakesBetweenCapturesAt90Hz) {
    run_focus_replay(nullptr, {}, true, edit_wake_e::before_capture);
  }

  TEST(LiveHostSbsPacingGpuTest, LiveDepthWakesBeforeVideoPicturesAt60On90Hz) {
    run_focus_replay(nullptr, {}, true, edit_wake_e::before_video_capture);
  }

  TEST(LiveHostSbsPacingGpuTest, WideVideoRegionAt90Hz) {
    // Visible part of a scrolled browser video on a 3840x2160 capture.
    run_focus_replay(nullptr, {}, false, edit_wake_e::on_capture, {277, 132, 2811, 1181});
  }

  TEST(LiveHostSbsPacingGpuTest, FocusDumpRecordsActualStereoDraw) {
    const char *root = std::getenv("APOLLO_SBS_DUMP");
    if (!root || !std::getenv("APOLLO_FOCUS_TEXT_DUMP")) GTEST_SKIP() << "Set a dedicated empty dump directory";
    ASSERT_TRUE(std::filesystem::is_directory(root) && std::filesystem::is_empty(root));
    run_focus_replay(root);
  }

  namespace probe = platf::dxgi::converter_test_observer;

  // Copy values only: diagnostic resource aliases must not outlive their observed conversion.
  struct pacing_event_t {
    probe::event_e kind {};
    std::uint64_t conversion = 0, model = 0, target = 0, before = 0, after = 0;
    std::uint64_t actual_pixels = 0;
    std::int64_t source = 0, current = 0, packed_source = 0;
    bool flat = false, repeat = false, current_publication = false;
    bool current_capture_key = false, prior_capture_key = false;
    bool submitted = false;
    bool held = false, queried_busy = false, pending_target = false;
    bool packed_valid = false, route_matches = false;
  };

  pacing_event_t copy_event(const probe::event_t &event) noexcept {
    pacing_event_t copy;
    copy.kind = event.kind;
    copy.conversion = event.conversion;
    copy.model = event.model_frame;
    copy.target = event.literal_query_target_frame;
    copy.before = event.watermark_before;
    copy.after = event.watermark_after;
    copy.actual_pixels = event.actual_draw_pixel_source;
    copy.source = event.source_stamp_ticks;
    copy.current = event.current_source_stamp_ticks;
    copy.packed_source = event.pixel_source_stamp_ticks;
    copy.flat = event.flat;
    copy.repeat = event.repeat;
    copy.current_capture_key = event.current_capture_key;
    copy.prior_capture_key = event.prior_capture_key;
    copy.current_publication = event.publication_current;
    copy.submitted = event.force_infer || event.gpu_undecided;
    copy.held = event.gate_entered && !event.gate_released;
    copy.queried_busy = event.query_observed && event.literal_last_query_result == CUDA_ERROR_NOT_READY;
    copy.packed_valid = event.packed_valid;
    copy.route_matches = event.route_matches;
    for (std::size_t slot = 0; slot < event.slot_frames.size(); ++slot) {
      copy.pending_target |= event.slot_pending[slot] && event.slot_frames[slot] == copy.target;
    }
    return copy;
  }

  struct pacing_delivery_t {
    fixture::native_pacing_delivery_t call;
    clock_t::time_point previous_finished {};
    pacing_event_t output;

    bool owns_packet(const video::encoded_packet_t &packet) const {
      return call.result == 0 && packet.processing_started &&
             *packet.processing_started > previous_finished &&
             *packet.processing_started <= call.started &&
             packet.encoded_timestamp >= call.finished;
    }
  };

  struct held_pacing_t {
    std::mutex mutex;
    std::atomic<std::int64_t> held_source {0};
    video::img_event_t images;
    safe::mail_t mail;
    std::shared_ptr<platf::img_t> next_capture;
    std::weak_ptr<platf::img_t> held_image;
    std::vector<pacing_event_t> events;
    std::vector<fixture::native_pacing_poll_t> polls;
    std::vector<pacing_delivery_t> deliveries;
    pacing_event_t last_output, held_output;
    clock_t::time_point previous_finished {}, stop_requested {};
    std::int64_t next_stamp = 0;
    std::uint64_t next_held_conversion = 0;
    bool stop_case = false, next_published = false, next_observed_held = false;
    bool pending_image_alive = false, callback_failed = false;
    bool qualified_owner = false, owner_policy_matched = true;

    static void record(void *opaque, const probe::event_t &event) noexcept {
      auto &self = *static_cast<held_pacing_t *>(opaque);
      try {
        std::lock_guard lock {self.mutex};
        const auto copy = copy_event(event);
        self.events.push_back(copy);
        if (event.kind != probe::event_e::convert_end && event.kind != probe::event_e::packed_repeat) {
          return;
        }
        self.last_output = copy;
        if (!self.next_published && copy.current == self.held_source.load() &&
            copy.held && copy.queried_busy && copy.pending_target) {
          self.held_output = copy;
          const auto captured = clock_t::now();
          self.next_stamp = captured.time_since_epoch().count();
          self.next_capture->frame_timestamp = self.next_capture->content_timestamp = captured;
          self.next_published = true;
          self.images->raise(std::move(self.next_capture));
        } else if (self.next_published && copy.current == self.next_stamp &&
                   copy.held && copy.queried_busy && copy.pending_target) {
          if (!self.next_observed_held) {
            self.next_observed_held = true;
            self.next_held_conversion = copy.conversion;
          }
          self.pending_image_alive = !self.held_image.expired();
          if (self.stop_case && self.stop_requested == clock_t::time_point {}) {
            // The owner has actually delivered C with B still held. Normal lifecycle checks
            // must win before encoding C; no test-thread sleep or scheduling race is required.
            self.stop_requested = clock_t::now();
            self.mail->event<bool>(mail::shutdown)->raise(true);
            self.images->wake();
          }
        }
      } catch (...) {
        std::lock_guard lock {self.mutex};
        self.callback_failed = true;
      }
    }

    static void record_poll(void *opaque, const fixture::native_pacing_poll_t &poll) noexcept {
      auto &self = *static_cast<held_pacing_t *>(opaque);
      try {
        std::lock_guard lock {self.mutex};
        self.owner_policy_matched &=
          platf::host_sbs_completion_wait_available() == self.qualified_owner;
        self.polls.push_back(poll);
      } catch (...) {
        std::lock_guard lock {self.mutex};
        self.callback_failed = true;
      }
    }

    static void record_delivery(void *opaque, const fixture::native_pacing_delivery_t &call) noexcept {
      auto &self = *static_cast<held_pacing_t *>(opaque);
      try {
        std::lock_guard lock {self.mutex};
        self.deliveries.push_back({call, self.previous_finished, self.last_output});
        self.previous_finished = call.finished;
      } catch (...) {
        std::lock_guard lock {self.mutex};
        self.callback_failed = true;
      }
    }

    // processing_started is sampled immediately before the production convert call. Together
    // with consecutive real call boundaries it identifies a packet's exact conversion, even
    // when an older flat packet with the same content stamp retires after a later depth draw.
    bool is_matched_packet(const video::packet_t &packet, std::int64_t stamp) const {
      if (!packet->processing_started || !packet->content_timestamp ||
          packet->content_timestamp->time_since_epoch().count() != stamp) {
        return false;
      }
      return std::any_of(deliveries.begin(), deliveries.end(), [&](const auto &delivery) {
        const auto &output = delivery.output;
        return delivery.owns_packet(*packet) && output.source == stamp && output.model != 0 &&
               !output.flat && !output.repeat && output.current_publication;
      });
    }
  };

  struct held_pacing_case_t {
    bool stop = false;
    bool qualified_owner = false;
  };

  class LiveHostSbsHeldDepthGpuTest: public ::testing::TestWithParam<held_pacing_case_t> {};

  TEST_P(LiveHostSbsHeldDepthGpuTest, ExpiredDeliveryNewCaptureAndStopUseRealNativeOwnership) {
    const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
    if (!enabled || std::string_view {enabled} != "1") {
      GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
    }
    const auto adapter = nvidia_adapter();
    ASSERT_TRUE(adapter);
    // Both cases own the real CPU-only timer/process policy. A normal-priority encode owner
    // deliberately fails the shipping thread gate even if another presentation is active.
    const auto cpu_scheduling = platf::testing::acquire_presentation_cpu_scheduling_for_test();
    ASSERT_TRUE(cpu_scheduling);
    const auto scenario = GetParam();
    constexpr unsigned width = 1280, height = 720;
    held_pacing_t observed;
    observed.stop_case = scenario.stop;
    observed.qualified_owner = scenario.qualified_owner;
    observed.mail = std::make_shared<safe::mail_raw_t>();
    observed.images = std::make_shared<video::img_event_t::element_type>();
    fixture::native_pacing_fixture_t binding;
    binding.held_source_stamp_ticks = &observed.held_source;
    binding.hold_ms = 120;
    binding.converter_observer = {&observed, held_pacing_t::record};
    binding.record_poll = held_pacing_t::record_poll;
    binding.record_delivery = held_pacing_t::record_delivery;
    auto display = fixture::make_native_pacing_display(*adapter, width, height, binding);
    auto packets = std::make_shared<video::packet_queue_t::element_type>();
    auto shutdown = observed.mail->event<bool>(mail::shutdown);
    video::config_t config {};
    config.width = 2 * width;
    config.height = height;
    config.framerate = 90;
    config.framerateX100 = 9000;
    config.encodingFramerate = 90000;
    config.bitrate = 20000;
    config.slicesPerFrame = 1;
    config.numRefFrames = 1;
    config.encoderCscMode = 2;
    config.videoFormat = 1;
    config.sbs_mode = video::SBS_AI;
    config.sbs_depth_status_event = observed.mail->event<int>(mail::sbs_depth_status);
    config.sbs_depth_pipeline_ready_event = std::make_shared<safe::event_t<bool>>();
    config.stream_gamma_state = std::make_shared<video::stream_gamma_publisher_t>();

    std::vector<std::uint32_t> pixels(std::size_t(width) * height);
    for (unsigned y = 0; y < height; ++y) {
      for (unsigned x = 0; x < width; ++x) {
        pixels[std::size_t(y) * width + x] = (x / 64 + y / 48) % 2 ? 0xff3853a0u : 0xffa48b45u;
      }
    }
    auto first = fixture::upload_native_pacing_image(*display, pixels);
    for (auto &pixel : pixels) pixel ^= 0x00569662u;
    auto second = fixture::upload_native_pacing_image(*display, pixels);
    for (auto &pixel : pixels) pixel ^= 0x00a8531du;
    observed.next_capture = fixture::upload_native_pacing_image(*display, pixels);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    ASSERT_TRUE(observed.next_capture);
    models::live_model_preparation_t preparation(video::host_sbs_v2_depth_model(), {});
    video::detail::native_encode_loop_test_result_t result;
    std::exception_ptr loop_error;
    bool owner_scheduling_available = false;
    std::atomic<bool> loop_finished {false};
    std::vector<video::packet_t> received;
    std::int64_t last_index = 0;
    const auto collect = [&](video::packet_t packet) {
      EXPECT_GT(packet->data_size(), 0u);
      EXPECT_GT(packet->frame_index(), last_index);
      last_index = packet->frame_index();
      received.push_back(std::move(packet));
    };
    const auto has_matched_packet = [&](std::int64_t stamp) {
      std::lock_guard lock {observed.mutex};
      return std::any_of(received.begin(), received.end(), [&](const auto &packet) {
        return observed.is_matched_packet(packet, stamp);
      });
    };
    const auto await = [&](auto complete, auto limit) {
      while (!complete() && clock_t::now() < limit && !loop_finished.load()) {
        if (auto packet = packets->pop(20ms)) collect(std::move(packet));
      }
      return complete();
    };
    const auto first_stamp = clock_t::now();
    first->frame_timestamp = first->content_timestamp = first_stamp;
    const auto first_ticks = first_stamp.time_since_epoch().count();
    {
      std::jthread encoder([&](std::stop_token stop) {
        std::stop_callback stop_loop(stop, [&]() { shutdown->raise(true); observed.images->wake(); });
        try {
          const auto priority = scenario.qualified_owner ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_NORMAL;
          if (!SetThreadPriority(GetCurrentThread(), priority)) {
            throw std::runtime_error("Could not set the native fixture's encode-owner priority");
          }
          owner_scheduling_available = platf::host_sbs_completion_wait_available();
          result = video::detail::run_native_encode_loop_for_test(display, observed.mail, observed.images, config, packets);
        } catch (...) {
          loop_error = std::current_exception();
        }
        loop_finished.store(true);
      });
      observed.images->raise(std::move(first));
      const bool warm = await([&]() { return has_matched_packet(first_ticks); }, clock_t::now() + 30s);
      EXPECT_TRUE(warm) << "A must reach an authenticated draw and its exact native packet before arming B.";
      if (warm) {
        const auto captured = clock_t::now();
        second->frame_timestamp = second->content_timestamp = captured;
        {
          std::lock_guard lock {observed.mutex};
          observed.held_image = second;
          observed.held_source.store(captured.time_since_epoch().count());
        }
        observed.images->raise(std::move(second));
        const bool completed = await([&]() {
          if (observed.stop_case) return loop_finished.load();
          std::int64_t stamp;
          { std::lock_guard lock {observed.mutex}; stamp = observed.next_stamp; }
          return stamp != 0 && has_matched_packet(stamp);
        }, clock_t::now() + 5s);
        EXPECT_TRUE(completed);
      }
      encoder.request_stop();
    }
    // The real loop has drained and joined retrieval. Keep the queue running until its final
    // submitted pictures have been collected; queue_t::stop() deliberately hides queued values.
    while (auto packet = packets->pop(0ms)) collect(std::move(packet));
    packets->stop();
    if (loop_error) std::rethrow_exception(loop_error);
    EXPECT_TRUE(result.session_created);
    EXPECT_EQ(result.pipeline_depth, 2u);
    EXPECT_EQ(owner_scheduling_available, scenario.qualified_owner);
    EXPECT_NE(config.stream_gamma_state->current().generation, 0u);

    std::lock_guard lock {observed.mutex};
    EXPECT_FALSE(observed.callback_failed);
    EXPECT_TRUE(observed.owner_policy_matched);
    EXPECT_TRUE(observed.next_published);
    EXPECT_TRUE(observed.next_observed_held);
    EXPECT_TRUE(observed.pending_image_alive) << "B must remain owned after the source slot advances to C.";
    EXPECT_TRUE(observed.held_image.expired()) << "The joined loop teardown must retire B's final owner.";
    const auto &held = observed.held_output;
    EXPECT_TRUE(held.held && held.queried_busy && held.pending_target);
    EXPECT_NE(held.target, 0u);
    const auto next_held = std::find_if(observed.events.begin(), observed.events.end(), [&](const auto &event) {
      return event.conversion == observed.next_held_conversion &&
             (event.kind == probe::event_e::convert_end || event.kind == probe::event_e::packed_repeat);
    });
    ASSERT_NE(next_held, observed.events.end());
    EXPECT_FALSE(next_held->prior_capture_key) << "A busy prior poll needs no key for its retained source.";
    if (next_held->repeat) {
      EXPECT_FALSE(next_held->current_capture_key) << "A packed repeat needs no current source.";
    }
    const auto expired = std::find_if(observed.polls.begin(), observed.polls.end(), [&](const auto &poll) {
      return poll.conversion == held.conversion && !poll.ready &&
             (poll.timed_out || !poll.eligible) && poll.query_count > 0;
    });
    EXPECT_NE(expired, observed.polls.end()) << "The held source must survive a real expired/ineligible joined query.";
    std::size_t notification_arms = 0, notification_waits = 0, notification_pending_polls = 0;
    for (const auto &poll : observed.polls) {
      notification_arms += poll.notification_armed;
      notification_waits += poll.notification_waited;
      notification_pending_polls += poll.notification_callback_pending;
      if (!poll.eligible || !scenario.qualified_owner) {
        EXPECT_FALSE(poll.notification_armed);
        EXPECT_FALSE(poll.notification_waited);
      }
      if (!scenario.qualified_owner) {
        EXPECT_FALSE(poll.notification_callback_pending);
      }
    }
    if (scenario.qualified_owner) {
      EXPECT_TRUE(std::any_of(observed.polls.begin(), observed.polls.end(), [&](const auto &poll) {
        return poll.conversion == held.target && !poll.prior && !poll.ready && poll.timed_out &&
               poll.notification_armed && poll.notification_waited && poll.notification_callback_pending;
      })) << "The real gated B root must actually arm and wait, rather than only select notification policy.";
      EXPECT_TRUE(std::any_of(observed.polls.begin(), observed.polls.end(), [&](const auto &poll) {
        return poll.conversion == observed.next_held_conversion && poll.prior && !poll.ready &&
               poll.notification_callback_pending;
      })) << "C's held delivery/stop must retain B's actual outstanding notification callback.";
    }
    if (held.repeat) {
      EXPECT_EQ(held.before, held.after);
      EXPECT_TRUE(held.packed_valid && held.route_matches);
      EXPECT_EQ(held.packed_source, first_ticks);
    } else if (!held.flat) {
      // A can finish at the prior poll before B is admitted. The encoded delivery
      // may then legitimately draw that exact older source from its completed slot.
      EXPECT_EQ(held.source, first_ticks);
      EXPECT_GT(held.model, 0u);
      EXPECT_LT(held.model, held.target);
      EXPECT_TRUE(held.current_publication);
    }
    const auto fallback_delivery = std::find_if(
      observed.deliveries.begin(), observed.deliveries.end(), [&](const auto &delivery) {
        return delivery.output.conversion == held.conversion && delivery.call.source_timestamp &&
               delivery.call.source_timestamp->time_since_epoch().count() == observed.held_source.load();
      }
    );
    ASSERT_NE(fallback_delivery, observed.deliveries.end());
    if (held.repeat) {
      // A again while B is being made is not sent a second time: A's own packet went out, and
      // B follows as soon as it is ready.
      EXPECT_TRUE(std::any_of(received.begin(), received.end(), [&](const auto &packet) {
        return packet->content_timestamp && packet->content_timestamp->time_since_epoch().count() == first_ticks;
      })) << "The picture the held B delivery repeats must have been published.";
      EXPECT_FALSE(std::any_of(received.begin(), received.end(), [&](const auto &packet) {
        return fallback_delivery->owns_packet(*packet);
      })) << "A repeat of A while B is pending must not be encoded again.";
    } else {
      EXPECT_TRUE(std::any_of(received.begin(), received.end(), [&](const auto &packet) {
        const auto expected = held.flat ? observed.held_source.load() : first_ticks;
        return fallback_delivery->owns_packet(*packet) && packet->content_timestamp &&
               packet->content_timestamp->time_since_epoch().count() == expected;
      })) << "The held B delivery must publish the selected fallback as an actual native packet.";
    }
    std::uint64_t watermark = 0;
    for (const auto &event : observed.events) {
      if (event.kind == probe::event_e::convert_end || event.kind == probe::event_e::packed_repeat) {
        EXPECT_GE(event.after, event.before);
        EXPECT_GE(event.after, watermark);
        watermark = event.after;
      }
    }
    if (observed.stop_case) {
      EXPECT_NE(observed.stop_requested, clock_t::time_point {});
      for (const auto &packet : received) {
        EXPECT_NE(packet->content_timestamp, std::optional {clock_t::time_point {clock_t::duration {observed.next_stamp}}});
      }
      for (const auto &delivery : observed.deliveries) EXPECT_LE(delivery.call.started, observed.stop_requested);
      EXPECT_FALSE(std::any_of(observed.events.begin(), observed.events.end(), [&](const auto &event) {
        return event.kind == probe::event_e::ack && event.model == held.target;
      }));
    } else {
      const auto ack = std::find_if(observed.events.begin(), observed.events.end(), [&](const auto &event) {
        return event.kind == probe::event_e::ack && event.model == held.target &&
               event.source == observed.held_source.load() && event.current_publication;
      });
      EXPECT_NE(ack, observed.events.end()) << "Only an authentic joined completion may retire B.";
      const bool b_packet = std::any_of(received.begin(), received.end(), [&](const auto &packet) {
        return observed.is_matched_packet(packet, observed.held_source.load());
      });
      const bool b_drawn = std::any_of(observed.deliveries.begin(), observed.deliveries.end(), [&](const auto &delivery) {
        const auto &output = delivery.output;
        return output.model == held.target && output.source == observed.held_source.load() &&
               !output.flat && !output.repeat && output.current_publication;
      });
      EXPECT_EQ(b_packet, b_drawn);
      if (!b_drawn && ack != observed.events.end()) {
        // Either C was drawn flat before B retired, or the conversion that retired B went on to
        // admit C and to finish it within the same bounded wait, and so drew C itself.
        const bool flat_c_first = std::any_of(observed.events.begin(), ack, [&](const auto &event) {
          return event.current == observed.next_stamp && event.flat && event.actual_pixels > held.target;
        });
        const bool matched_c_with_ack = std::any_of(ack, observed.events.end(), [&](const auto &event) {
          return event.conversion == ack->conversion && event.current == observed.next_stamp &&
                 !event.flat && !event.repeat && event.actual_pixels > held.target;
        });
        EXPECT_TRUE(flat_c_first || matched_c_with_ack)
          << "A newer C draw, rather than a stale B delivery, must explain skipping B.";
      }
      EXPECT_TRUE(std::any_of(received.begin(), received.end(), [&](const auto &packet) {
        return observed.is_matched_packet(packet, observed.next_stamp);
      }));
      bool b_retired = false;
      for (const auto &event : observed.events) {
        b_retired |= event.kind == probe::event_e::ack && event.model == held.target;
        if (event.kind == probe::event_e::admission && event.current == observed.next_stamp && event.submitted) {
          EXPECT_TRUE(b_retired) << "C cannot enqueue while the exact B root is still pending.";
        }
      }
    }
    std::cout << "Live Host SBS held-depth arm=" << (observed.stop_case ? "stop" : "complete")
              << " scheduled_owner=" << scenario.qualified_owner
              << " packets=" << received.size() << " B_model=" << held.target
              << " C_held=" << observed.next_observed_held << " pending_owner=" << observed.pending_image_alive
              << " C_packed_repeat=" << next_held->repeat
              << " fallback=" << (held.repeat ? "packed-A" : held.flat ? "flat-B" : "matched-A") << '\n';
    std::cout << "Live Host SBS completion transport: scheduled_owner=" << scenario.qualified_owner
              << " policy_available=" << owner_scheduling_available << " armed=" << notification_arms
              << " waited=" << notification_waits << " callback_pending_polls=" << notification_pending_polls << '\n';
    for (const auto &poll : observed.polls) {
      if (poll.conversion < held.conversion) continue;
      std::cout << "Live Host SBS held-depth poll conversion=" << poll.conversion
                << " prior=" << poll.prior << " eligible=" << poll.eligible
                << " ready=" << poll.ready << " expired=" << poll.timed_out
                << " notification_armed=" << poll.notification_armed
                << " notification_waited=" << poll.notification_waited
                << " notification_callback_pending=" << poll.notification_callback_pending
                << " queries=" << poll.query_count << " wait_us="
                << std::chrono::duration_cast<std::chrono::microseconds>(poll.wait_duration).count() << '\n';
    }
  }

  INSTANTIATE_TEST_SUITE_P(
    RealNativeLoop, LiveHostSbsHeldDepthGpuTest,
    ::testing::Values(
      held_pacing_case_t {false, true}, held_pacing_case_t {true, true},
      held_pacing_case_t {false, false}, held_pacing_case_t {true, false}
    ),
    [](const ::testing::TestParamInfo<held_pacing_case_t> &info) {
      return std::string {info.param.stop ? "StopWhileHeld" : "Complete"} +
             (info.param.qualified_owner ? "ScheduledOwner" : "NormalOwner");
    }
  );

  // A local presenter converts on its own presenter thread, which is also the thread that waits
  // for depth. Every probe callback therefore runs synchronously on that one owner.
  struct local_depth_wait_t {
    std::atomic<std::int64_t> held_source {0};
    std::vector<pacing_event_t> events;
    std::vector<fixture::native_pacing_poll_t> polls;
    pacing_event_t held_output;
    bool held_observed = false, qualified_owner = false;
    bool owner_policy_matched = true, callback_failed = false;

    static void record(void *opaque, const probe::event_t &event) noexcept {
      auto &self = *static_cast<local_depth_wait_t *>(opaque);
      try {
        const auto copy = copy_event(event);
        self.events.push_back(copy);
        const bool output = event.kind == probe::event_e::convert_end || event.kind == probe::event_e::packed_repeat;
        if (!self.held_observed && output && copy.current == self.held_source.load() && copy.held && copy.queried_busy && copy.pending_target) {
          self.held_output = copy;
          self.held_observed = true;
        }
      } catch (...) {
        self.callback_failed = true;
      }
    }

    static void record_poll(void *opaque, const fixture::native_pacing_poll_t &poll) noexcept {
      auto &self = *static_cast<local_depth_wait_t *>(opaque);
      try {
        self.owner_policy_matched &=
          platf::host_sbs_completion_wait_available() == self.qualified_owner;
        self.polls.push_back(poll);
      } catch (...) {
        self.callback_failed = true;
      }
    }

    // An authenticated depth draw of this exact source, from one exact model frame when given.
    bool drew_depth(std::int64_t source, std::uint64_t model = 0) const {
      return std::any_of(events.begin(), events.end(), [&](const auto &event) {
        return event.kind == probe::event_e::convert_end && event.source == source && event.model != 0 &&
               (model == 0 || event.model == model) && !event.flat && !event.repeat && event.current_publication;
      });
    }
  };

  class LiveHostSbsLocalDepthWaitGpuTest: public ::testing::TestWithParam<bool> {};

  TEST_P(LiveHostSbsLocalDepthWaitGpuTest, HeldRootUsesTheRemoteQualificationAndFallbacks) {
    const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
    if (!enabled || std::string_view {enabled} != "1") {
      GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
    }
    const auto adapter = nvidia_adapter();
    ASSERT_TRUE(adapter);
    // As in the remote cases, the real CPU timer/process policy is owned throughout, so only the
    // presenter thread's own priority decides whether it qualifies.
    const auto cpu_scheduling = platf::testing::acquire_presentation_cpu_scheduling_for_test();
    ASSERT_TRUE(cpu_scheduling);
    const bool qualified_owner = GetParam();
    constexpr unsigned width = 1280, height = 720;
    local_depth_wait_t observed;
    observed.qualified_owner = qualified_owner;
    fixture::native_pacing_fixture_t binding;
    binding.held_source_stamp_ticks = &observed.held_source;
    binding.hold_ms = 120;
    binding.converter_observer = {&observed, local_depth_wait_t::record};
    binding.record_poll = local_depth_wait_t::record_poll;
    auto display = fixture::make_native_pacing_display(*adapter, width, height, binding);
    std::vector<std::uint32_t> pixels(std::size_t(width) * height);
    for (unsigned y = 0; y < height; ++y) {
      for (unsigned x = 0; x < width; ++x) {
        pixels[std::size_t(y) * width + x] = (x / 64 + y / 48) % 2 ? 0xff3853a0u : 0xffa48b45u;
      }
    }
    auto first = fixture::upload_native_pacing_image(*display, pixels);
    for (auto &pixel : pixels) {
      pixel ^= 0x00569662u;
    }
    auto second = fixture::upload_native_pacing_image(*display, pixels);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    models::live_model_preparation_t preparation(video::host_sbs_v2_depth_model(), {});

    std::exception_ptr owner_error;
    bool owner_scheduling_available = false, warm = false, completed = false;
    std::int64_t first_ticks = 0, second_ticks = 0;
    std::jthread owner([&]() {
      try {
        // The local presenter thread runs at platf::thread_priority_e::high (ABOVE_NORMAL).
        const auto priority = qualified_owner ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_NORMAL;
        if (!SetThreadPriority(GetCurrentThread(), priority)) {
          throw std::runtime_error("Could not set the local fixture's presenter priority");
        }
        owner_scheduling_available = platf::host_sbs_completion_wait_available();
        fixture::native_pacing_local_converter_t converter(display, video::SBS_AI);
        // Each admitted draw gets the presenter's own one-refresh render budget at 60 Hz. The
        // fixture stands in for DXGI's frame-latency gate by waiting out that interval.
        platf::dxgi::detail::local_presenter_schedule_t schedule {60000};
        const auto present = [&](platf::img_t &image) {
          const auto target = schedule.begin_frame(clock_t::now());
          if (!converter.convert(image, target)) {
            throw std::runtime_error("Local pacing conversion failed");
          }
          schedule.record_presented();
          std::this_thread::sleep_until(target);
        };
        const auto stamp = [](platf::img_t &image) {
          const auto captured = clock_t::now();
          image.frame_timestamp = image.content_timestamp = captured;
          return captured.time_since_epoch().count();
        };
        first_ticks = stamp(*first);
        const auto warm_limit = clock_t::now() + 30s;
        while (!(warm = observed.drew_depth(first_ticks)) && clock_t::now() < warm_limit) {
          present(*first);
        }
        if (!warm) {
          return;
        }
        // B's joined root is held busy for longer than several render budgets.
        second_ticks = stamp(*second);
        observed.held_source.store(second_ticks);
        const auto complete_limit = clock_t::now() + 5s;
        while (!(completed = observed.drew_depth(second_ticks, observed.held_output.target)) &&
               clock_t::now() < complete_limit) {
          present(*second);
        }
      } catch (...) {
        owner_error = std::current_exception();
      }
    });
    owner.join();
    // The presenter's device is gone: let its pipeline retire before the next test runs.
    video::detail::drain_async_teardown_workers_for_test();
    if (owner_error) {
      std::rethrow_exception(owner_error);
    }
    ASSERT_TRUE(warm) << "A must reach an authenticated local depth draw before B is held.";
    EXPECT_EQ(owner_scheduling_available, qualified_owner);
    EXPECT_FALSE(observed.callback_failed);
    EXPECT_TRUE(observed.owner_policy_matched);
    ASSERT_TRUE(observed.held_observed) << "B's local conversion must present while its joined root is busy.";
    const auto &held = observed.held_output;
    EXPECT_NE(held.target, 0u);
    // The held-source fallback presents older output and never draws the busy root.
    EXPECT_NE(held.model, held.target);
    if (!held.repeat && !held.flat) {
      EXPECT_EQ(held.source, first_ticks);
      EXPECT_GT(held.model, 0u);
      EXPECT_LT(held.model, held.target);
      EXPECT_TRUE(held.current_publication);
    }
    EXPECT_TRUE(completed) << "B's authentic joined completion must reach a local depth draw.";
    const auto same_frame = std::find_if(observed.polls.begin(), observed.polls.end(), [&](const auto &poll) {
      return poll.conversion == held.target && !poll.prior && poll.eligible;
    });
    ASSERT_NE(same_frame, observed.polls.end()) << "B's own same-frame poll must have a render budget.";
    EXPECT_FALSE(same_frame->ready);
    EXPECT_TRUE(same_frame->timed_out);
    std::size_t notification_arms = 0, notification_waits = 0, notification_pending_polls = 0;
    for (const auto &poll : observed.polls) {
      notification_arms += poll.notification_armed;
      notification_waits += poll.notification_waited;
      notification_pending_polls += poll.notification_callback_pending;
      if (!poll.eligible || !qualified_owner) {
        EXPECT_FALSE(poll.notification_armed);
        EXPECT_FALSE(poll.notification_waited);
      }
      if (!qualified_owner) {
        EXPECT_FALSE(poll.notification_callback_pending);
      }
    }
    if (qualified_owner) {
      EXPECT_TRUE(same_frame->notification_armed && same_frame->notification_waited && same_frame->notification_callback_pending)
        << "A qualified local presenter must arm and wait on B's real root.";
      const bool retained = std::any_of(observed.polls.begin(), observed.polls.end(), [&](const auto &poll) {
        return poll.prior && !poll.ready && poll.notification_callback_pending;
      });
      EXPECT_TRUE(retained) << "Later local conversions must retain B's outstanding notification callback.";
    } else {
      EXPECT_GT(same_frame->query_count, 1u) << "An unqualified local presenter yield-polls its budget.";
    }
    const auto fallback = held.repeat ? "packed-A" : held.flat ? "flat-B" :
                                                                 "matched-A";
    std::cout << "Live Host SBS local depth wait: scheduled_owner=" << qualified_owner
              << " policy_available=" << owner_scheduling_available << " B_model=" << held.target
              << " fallback=" << fallback
              << " armed=" << notification_arms << " waited=" << notification_waits
              << " callback_pending_polls=" << notification_pending_polls
              << " same_frame_queries=" << same_frame->query_count << " same_frame_wait_us="
              << std::chrono::duration_cast<std::chrono::microseconds>(same_frame->wait_duration).count() << '\n';
  }

  TEST(LiveHostSbsFlatFallbackGpuTest, FailedEstimatorRetiresWithItsDeviceWhichIsThenReleased) {
    const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
    if (!enabled || std::string_view {enabled} != "1") {
      GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
    }
    const auto adapter = nvidia_adapter();
    ASSERT_TRUE(adapter);
    constexpr unsigned width = 1280, height = 720;
    local_depth_wait_t observed;
    fixture::native_pacing_fixture_t binding;
    binding.held_source_stamp_ticks = &observed.held_source;
    binding.converter_observer = {&observed, local_depth_wait_t::record};
    auto display = fixture::make_native_pacing_display(*adapter, width, height, binding);
    std::vector<std::uint32_t> pixels(std::size_t(width) * height);
    for (unsigned y = 0; y < height; ++y) {
      for (unsigned x = 0; x < width; ++x) {
        pixels[std::size_t(y) * width + x] = (x / 64 + y / 48) % 2 ? 0xff3853a0u : 0xffa48b45u;
      }
    }
    auto image = fixture::upload_native_pacing_image(*display, pixels);
    ASSERT_TRUE(image);
    models::live_model_preparation_t preparation(video::host_sbs_v2_depth_model(), {});

    std::exception_ptr owner_error;
    bool warm = false, present_before = false, present_after = true, drew_flat = false;
    std::size_t parked_at_failure = 0, parked_while_drawing = 0;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    std::jthread owner([&]() {
      try {
        fixture::native_pacing_local_converter_t converter(display, video::SBS_AI);
        device = converter.device();
        platf::dxgi::detail::local_presenter_schedule_t schedule {60000};
        const auto present = [&]() {
          const auto target = schedule.begin_frame(clock_t::now());
          const bool converted = converter.convert(*image, target);
          schedule.record_presented();
          std::this_thread::sleep_until(target);
          return converted;
        };
        const auto captured = clock_t::now();
        image->frame_timestamp = image->content_timestamp = captured;
        const auto ticks = captured.time_since_epoch().count();
        const auto warm_limit = clock_t::now() + 30s;
        while (!(warm = observed.drew_depth(ticks)) && clock_t::now() < warm_limit) {
          if (!present()) {
            throw std::runtime_error("Local pacing conversion failed");
          }
        }
        if (!warm) {
          return;
        }
        present_before = converter.estimator_present();
        converter.fail_depth_pipeline_flat();
        present_after = converter.estimator_present();
        parked_at_failure = converter.parked_failed_estimators();
        drew_flat = present();
        parked_while_drawing = converter.parked_failed_estimators();
      } catch (...) {
        owner_error = std::current_exception();
      }
    });
    owner.join();
    // The device is gone, so nothing draws with it: its parked estimator's teardown may run.
    video::detail::drain_async_teardown_workers_for_test();
    if (owner_error) {
      std::rethrow_exception(owner_error);
    }
    ASSERT_TRUE(warm) << "The estimator must draw depth before the fallback.";
    EXPECT_TRUE(present_before);
    EXPECT_FALSE(present_after);
    EXPECT_EQ(parked_at_failure, 1u) << "A failed estimator must not retire while its device draws.";
    EXPECT_TRUE(drew_flat) << "The device keeps drawing flat after the fallback.";
    EXPECT_EQ(parked_while_drawing, 1u);
    // Its pipeline retired and its immediate context was cleared and flushed: nothing but this
    // test holds the device, so D3D11 destroys it (with its VRAM and driver threads) on release.
    ASSERT_TRUE(device);
    device->AddRef();
    EXPECT_EQ(device->Release(), 1u) << "A retired drawing device must not stay alive.";
  }

  INSTANTIATE_TEST_SUITE_P(
    RealLocalPresenter,
    LiveHostSbsLocalDepthWaitGpuTest,
    ::testing::Bool(),
    [](const ::testing::TestParamInfo<bool> &info) {
      return std::string {info.param ? "ScheduledOwner" : "NormalOwner"};
    }
  );

  struct repeat_coalescing_probe_t {
    struct submitted_t {
      int frame;
      std::optional<clock_t::time_point> content;
      bool while_held;
    };

    std::mutex mutex;
    std::condition_variable changed;
    std::atomic<bool> callback_failed {false};
    std::vector<submitted_t> submitted;
    std::vector<pacing_delivery_t> deliveries;
    pacing_event_t last_output;
    clock_t::time_point previous_finished {};
    std::uint32_t pending_slots = 0;
    std::int64_t first_stamp = 0, next_stamp = 0;
    int held_frame = 0;
    unsigned coalesced = 0;
    bool armed = false, entered = false, release_requested = false, exited = false;
    bool gate_timed_out = false, next_draw_while_held = false;

    static void record(void *opaque, const probe::event_t &event) noexcept {
      auto &self = *static_cast<repeat_coalescing_probe_t *>(opaque);
      if (event.kind != probe::event_e::convert_end && event.kind != probe::event_e::packed_repeat) {
        return;
      }
      try {
        std::lock_guard lock {self.mutex};
        pacing_event_t output;
        output.kind = event.kind;
        output.conversion = event.conversion;
        output.model = event.model_frame;
        output.source = event.source_stamp_ticks;
        output.current = event.current_source_stamp_ticks;
        output.actual_pixels = event.actual_draw_pixel_source;
        output.flat = event.flat;
        output.repeat = event.repeat;
        output.current_publication = event.publication_current;
        self.last_output = output;
        self.pending_slots = event.pending_slots;
        self.next_draw_while_held |= self.entered && !self.exited && !self.release_requested &&
                                     self.next_stamp != 0 && output.current == self.next_stamp &&
                                     !output.repeat && event.native_planes_written &&
                                     (output.source == self.next_stamp || output.flat || event.cached_current_colour);
        self.changed.notify_all();
      } catch (...) {
        self.callback_failed.store(true);
        self.changed.notify_all();
      }
    }

    static void record_delivery(void *opaque, const fixture::native_pacing_delivery_t &call) noexcept {
      auto &self = *static_cast<repeat_coalescing_probe_t *>(opaque);
      try {
        std::lock_guard lock {self.mutex};
        self.deliveries.push_back({call, self.previous_finished, self.last_output});
        self.previous_finished = call.finished;
        self.changed.notify_all();
      } catch (...) {
        self.callback_failed.store(true);
        self.changed.notify_all();
      }
    }

    void release() {
      std::lock_guard lock {mutex};
      release_requested = true;
      changed.notify_all();
    }

    template<class Predicate>
    bool await(Predicate predicate, std::chrono::milliseconds timeout) {
      std::unique_lock lock {mutex};
      changed.wait_for(lock, timeout, [&]() {
        return predicate() || callback_failed.load();
      });
      return predicate() && !callback_failed.load();
    }
  };

  TEST(LiveHostSbsPacingGpuTest, CoalescesBusyRepeatBeforeNewNativeSubmission) {
    const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
    if (!enabled || std::string_view {enabled} != "1") {
      GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
    }
    const auto adapter = nvidia_adapter();
    ASSERT_TRUE(adapter);
    // The held retirement is shorter than this ordinary keepalive interval. A due keepalive
    // intentionally retains the production drain behavior and is not the operation under test.
    const auto previous_minimum_fps = config::video.minimum_fps_target;
    config::video.minimum_fps_target = 0.05;
    const auto restore_minimum_fps = util::fail_guard([&]() {
      config::video.minimum_fps_target = previous_minimum_fps;
    });
    constexpr unsigned width = 1280, height = 720;
    repeat_coalescing_probe_t observed;
    fixture::native_pacing_fixture_t binding;
    binding.converter_observer = {&observed, repeat_coalescing_probe_t::record};
    binding.record_delivery = repeat_coalescing_probe_t::record_delivery;
    auto display = fixture::make_native_pacing_display(*adapter, width, height, binding);
    auto mail = std::make_shared<safe::mail_raw_t>();
    auto images = std::make_shared<video::img_event_t::element_type>();
    auto packets = std::make_shared<video::packet_queue_t::element_type>();
    auto shutdown = mail->event<bool>(mail::shutdown);
    auto idr = mail->event<bool>(mail::idr);
    video::config_t config {};
    config.width = 2 * width;
    config.height = height;
    config.framerate = 90;
    config.framerateX100 = 9000;
    config.encodingFramerate = 90000;
    config.bitrate = 20000;
    config.slicesPerFrame = 1;
    config.numRefFrames = 1;
    config.encoderCscMode = 2;
    config.videoFormat = 1;
    config.sbs_mode = video::SBS_AI;
    config.sbs_depth_status_event = mail->event<int>(mail::sbs_depth_status);
    config.sbs_depth_pipeline_ready_event = std::make_shared<safe::event_t<bool>>();
    config.encode_wake = std::make_shared<video::encode_wake_t>();

    std::vector<std::uint32_t> pixels(std::size_t(width) * height);
    for (unsigned y = 0; y < height; ++y) {
      for (unsigned x = 0; x < width; ++x) {
        pixels[std::size_t(y) * width + x] = (x / 64 + y / 48) % 2 ? 0xff3853a0u : 0xffa48b45u;
      }
    }
    auto first = fixture::upload_native_pacing_image(*display, pixels);
    for (auto &pixel : pixels) {
      pixel ^= 0x00569662u;
    }
    auto next = fixture::upload_native_pacing_image(*display, pixels);
    auto skipped = fixture::upload_native_pacing_image(*display, pixels);
    ASSERT_TRUE(first);
    ASSERT_TRUE(next);
    ASSERT_TRUE(skipped);
    models::live_model_preparation_t preparation(video::host_sbs_v2_depth_model(), {});
    const auto captured = clock_t::now();
    first->frame_timestamp = first->content_timestamp = captured;
    observed.first_stamp = captured.time_since_epoch().count();
    // Match a real session's gamma owner so the first valid submit retires initial proof work.
    config.stream_gamma_state = std::make_shared<video::stream_gamma_publisher_t>();

    video::detail::native_encode_loop_test_hooks_t hooks;
    hooks.before_retrieve = [&](int frame, std::optional<clock_t::time_point> content) noexcept {
      try {
        std::unique_lock lock {observed.mutex};
        if (!observed.armed || observed.entered || !content || content->time_since_epoch().count() != observed.first_stamp) {
          return;
        }
        observed.held_frame = frame;
        observed.entered = true;
        observed.changed.notify_all();
        if (!observed.changed.wait_for(lock, 10s, [&]() {
              return observed.release_requested;
            })) {
          observed.gate_timed_out = true;
        }
        observed.exited = true;
        observed.changed.notify_all();
      } catch (...) {
        observed.callback_failed.store(true);
        observed.changed.notify_all();
      }
    };
    hooks.after_submit = [&](int frame, std::optional<clock_t::time_point> content) noexcept {
      try {
        std::lock_guard lock {observed.mutex};
        observed.submitted.push_back({frame, content, observed.entered && !observed.exited && !observed.release_requested});
        observed.changed.notify_all();
      } catch (...) {
        observed.callback_failed.store(true);
        observed.changed.notify_all();
      }
    };
    hooks.repeat_coalesced = [&]() noexcept {
      try {
        std::lock_guard lock {observed.mutex};
        if (observed.entered && !observed.exited && !observed.release_requested) {
          ++observed.coalesced;
          observed.changed.notify_all();
        }
      } catch (...) {
        observed.callback_failed.store(true);
        observed.changed.notify_all();
      }
    };

    video::detail::native_encode_loop_test_result_t result;
    std::exception_ptr loop_error;
    std::atomic<bool> loop_finished {false};
    std::vector<video::packet_t> received;
    std::int64_t last_index = 0;
    const auto collect = [&](video::packet_t packet) {
      EXPECT_GT(packet->data_size(), 0u);
      EXPECT_GT(packet->frame_index(), last_index);
      last_index = packet->frame_index();
      received.push_back(std::move(packet));
    };
    const auto await_packets = [&](auto complete, auto limit) {
      while (!complete() && clock_t::now() < limit && !loop_finished.load()) {
        if (auto packet = packets->pop(20ms)) {
          collect(std::move(packet));
        }
      }
      return complete();
    };
    {
      std::jthread encoder([&](std::stop_token stop) {
        std::stop_callback stop_loop(stop, [&]() {
          shutdown->raise(true);
          images->wake();
        });
        try {
          result = video::detail::run_native_encode_loop_for_test(display, mail, images, config, packets, hooks);
        } catch (...) {
          loop_error = std::current_exception();
        }
        loop_finished.store(true);
        observed.changed.notify_all();
      });
      // This guard precedes jthread destruction on every fatal assertion/exception path.
      const auto release_before_join = util::fail_guard([&]() {
        observed.release();
        shutdown->raise(true);
        images->wake();
      });
      images->raise(first);
      auto next_warm_capture = clock_t::now() + 100ms;
      const bool warm = await_packets([&]() {
        bool authenticated = false;
        bool settled = false;
        {
          std::lock_guard lock {observed.mutex};
          authenticated = std::any_of(received.begin(), received.end(), [&](const auto &packet) {
            return packet->content_timestamp == captured &&
                   std::any_of(observed.deliveries.begin(), observed.deliveries.end(), [&](const auto &delivery) {
                     return delivery.owns_packet(*packet) && delivery.output.model != 0 &&
                            delivery.output.source == observed.first_stamp &&
                            !delivery.output.flat && !delivery.output.repeat && delivery.output.current_publication;
                   });
          });
          settled = observed.pending_slots == 0 && !observed.submitted.empty() &&
                    observed.submitted.back().frame == last_index;
        }
        // A cold build can start after A's first flat output. Feed the retained capture during
        // startup so the deliberately long keepalive cannot delay adoption of the ready model.
        const auto now = clock_t::now();
        if (!authenticated && now >= next_warm_capture) {
          images->raise(first);
          next_warm_capture = now + 100ms;
        }
        return authenticated && settled && config.stream_gamma_state->current().generation != 0;
      },
                                      clock_t::now() + 30s);
      ASSERT_TRUE(warm) << "A must settle and publish its authenticated native packet before retrieval is held.";
      {
        std::lock_guard lock {observed.mutex};
        observed.armed = true;
      }
      // Recovery submits the committed A input without requiring another warp.
      idr->raise(true);
      config.encode_wake->wake();
      ASSERT_TRUE(observed.await([&]() {
        return observed.entered;
      },
                                 3s));
      // Capture can deliver metadata without pixels while a source handoff is in progress.
      // The converter keeps the committed input, which still has a picture in flight here.
      skipped->pixels_skipped = true;
      skipped->conversion_needed = true;
      skipped->frame_timestamp = clock_t::now();
      skipped->content_timestamp = captured;
      images->raise(std::move(skipped));
      ASSERT_TRUE(observed.await([&]() {
        return observed.coalesced != 0;
      },
                                 3s));
      {
        std::lock_guard lock {observed.mutex};
        ASSERT_FALSE(observed.exited);
        ASSERT_FALSE(observed.gate_timed_out);
        ASSERT_EQ(observed.submitted.back().frame, observed.held_frame)
          << "Coalescing must not submit or allocate an additional native frame.";
      }

      const auto next_captured = clock_t::now();
      next->frame_timestamp = next->content_timestamp = next_captured;
      {
        std::lock_guard lock {observed.mutex};
        observed.next_stamp = next_captured.time_since_epoch().count();
      }
      images->raise(std::move(next));
      ASSERT_TRUE(observed.await([&]() {
        return observed.next_draw_while_held &&
               std::any_of(observed.submitted.begin(), observed.submitted.end(), [&](const auto &picture) {
                 return picture.content == next_captured && picture.while_held;
               });
      },
                                 3s))
        << "The actual next source must write native planes and submit before A retrieval resumes.";
      int held_frame, next_frame;
      {
        std::lock_guard lock {observed.mutex};
        ASSERT_FALSE(observed.exited);
        held_frame = observed.held_frame;
        const auto submitted = std::find_if(observed.submitted.begin(), observed.submitted.end(), [&](const auto &picture) {
          return picture.content == next_captured && picture.while_held;
        });
        ASSERT_NE(submitted, observed.submitted.end());
        next_frame = submitted->frame;
        EXPECT_EQ(next_frame, held_frame + 1);
      }
      observed.release();
      ASSERT_TRUE(await_packets([&]() {
        return std::any_of(received.begin(), received.end(), [&](const auto &packet) {
          return packet->frame_index() == next_frame && packet->content_timestamp == next_captured;
        });
      },
                                clock_t::now() + 3s));
      const auto held_packet = std::find_if(received.begin(), received.end(), [&](const auto &packet) {
        return packet->frame_index() == held_frame;
      });
      const auto next_packet = std::find_if(received.begin(), received.end(), [&](const auto &packet) {
        return packet->frame_index() == next_frame;
      });
      ASSERT_NE(held_packet, received.end());
      ASSERT_NE(next_packet, received.end());
      EXPECT_LT(held_packet, next_packet);
      EXPECT_EQ((*held_packet)->content_timestamp, captured);
      {
        std::lock_guard lock {observed.mutex};
        EXPECT_TRUE(std::any_of(observed.deliveries.begin(), observed.deliveries.end(), [&](const auto &delivery) {
          return delivery.owns_packet(**next_packet) && delivery.output.current == observed.next_stamp &&
                 !delivery.output.repeat && delivery.output.actual_pixels != 0;
        }));
      }
      encoder.request_stop();
    }
    while (auto packet = packets->pop(0ms)) {
      collect(std::move(packet));
    }
    packets->stop();
    if (loop_error) {
      std::rethrow_exception(loop_error);
    }
    EXPECT_TRUE(result.session_created);
    EXPECT_EQ(result.pipeline_depth, 2u);
    EXPECT_FALSE(observed.callback_failed.load());
    EXPECT_FALSE(observed.gate_timed_out);
    EXPECT_TRUE(observed.next_draw_while_held);
    ::testing::Test::RecordProperty("coalesced_while_retrieval_held", observed.coalesced);
    ::testing::Test::RecordProperty("held_native_frame", observed.held_frame);
  }
}  // namespace
