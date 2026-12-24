/**
 * @file tests/unit/test_host_sbs_given_text_gpu.cpp
 * @brief A text mask the host is given, through the whole estimator: a text game's own text
 *        takes the same chain as a video subtitle, with the mask network left out.
 */
#include "../tests_common.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <d3d11.h>
#include <filesystem>
#include <optional>
#include <src/depth_coordinate_v2.h>
#include <src/host_sbs/adaptive_submission.h>
#include <src/host_sbs/gpu_completion_receipt.h>
#include <src/model_manager.h>
#include <src/platform/windows/host_sbs_pipeline.h>
#include <src/video.h>
#include <src/video_depth_estimator.h>
#include <string_view>
#include <tests/fixtures/d3d11_device_release.h>
#include <thread>
#include <vector>
#include <wincodec.h>
#include <wrl/client.h>

namespace {
  using Microsoft::WRL::ComPtr;
  namespace v2 = models::depth_coordinate_v2;
  namespace receipt = models::host_sbs_gpu_completion_receipt;

  constexpr UINT width = 1920u, height = 1080u;
  // The helper's text: two lines of upright bars, eight pixels wide and eight apart, on a dark
  // plate, as a text game's dialogue box has them. The mask's rows are the text's, in steps of 16.
  constexpr UINT plate_left = 580u, plate_right = 1324u, rows_top = 192u, rows = 144u;
  constexpr UINT line_left = 600u, line_right = 1304u;
  constexpr std::array<std::array<UINT, 2u>, 2u> lines {{{208u, 248u}, {280u, 320u}}};
  constexpr std::size_t bar_pixels_per_line = static_cast<std::size_t>((line_right - line_left) / 2u) * 40u;

  bool on_bar(UINT x) {
    return x >= line_left && x < line_right && ((x - line_left) / 8u) % 2u == 0u;
  }

  int line_of(UINT y) {
    for (std::size_t line = 0u; line < lines.size(); ++line) {
      if (y >= lines[line][0] && y < lines[line][1]) {
        return static_cast<int>(line);
      }
    }
    return -1;
  }
}  // namespace

TEST(TensorRtGivenTextGpuTest, AGivenMaskTakesTheSharedTextChainWithoutTheMaskNetwork) {
  const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
  if (!enabled || std::string_view {enabled} != "1") {
    GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
  }
  // A committed frame is the scene, so that the depth is one the camera can settle on.
  const auto image_path = std::filesystem::path {SUNSHINE_SOURCE_DIR} /
                          "tools/sbsbench/clips/subtitle_cjk_dense/frame_00008.png";
  ASSERT_EQ(models::file_sha256_hex(image_path), "4e8e31f48ff3d209f924e81224b1b25f055d3c94bb481d7eaf304a1aaedae406");
  struct com_scope_t {
    HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    ~com_scope_t() {
      if (SUCCEEDED(status)) {
        CoUninitialize();
      }
    }
  } com_scope;
  ASSERT_TRUE(SUCCEEDED(com_scope.status) || com_scope.status == RPC_E_CHANGED_MODE);
  UINT image_width = 0u, image_height = 0u;
  std::vector<std::uint32_t> image_pixels;
  {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> image;
    ComPtr<IWICFormatConverter> converter;
    ASSERT_TRUE(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))));
    ASSERT_TRUE(SUCCEEDED(factory->CreateDecoderFromFilename(image_path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)));
    ASSERT_TRUE(SUCCEEDED(decoder->GetFrame(0u, &image)));
    ASSERT_TRUE(SUCCEEDED(image->GetSize(&image_width, &image_height)));
    ASSERT_TRUE(SUCCEEDED(factory->CreateFormatConverter(&converter)));
    ASSERT_TRUE(SUCCEEDED(converter->Initialize(image.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)));
    image_pixels.resize(static_cast<std::size_t>(image_width) * image_height);
    ASSERT_TRUE(SUCCEEDED(converter->CopyPixels(nullptr, image_width * 4u, static_cast<UINT>(image_pixels.size() * 4u), reinterpret_cast<BYTE *>(image_pixels.data()))));
  }

  // Declared first, so the device is really released after the test's other D3D11 objects.
  d3d11_device_release_fixture::device_release_t device_release;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL actual {};
  constexpr D3D_FEATURE_LEVEL requested[] {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, requested, static_cast<UINT>(std::size(requested)), D3D11_SDK_VERSION, &device, &actual, &context)));
  device_release.watch(context.Get());

  const auto texture = [&](const std::vector<std::uint32_t> &pixels, ComPtr<ID3D11ShaderResourceView> &view) {
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA initial {pixels.data(), width * 4u, 0u};
    ComPtr<ID3D11Texture2D> made;
    return SUCCEEDED(device->CreateTexture2D(&desc, &initial, &made)) && SUCCEEDED(device->CreateShaderResourceView(made.Get(), nullptr, &view));
  };
  // The captured picture: the scene, the plate, and the bars of the lines `shown` names.
  const auto picture = [&](std::array<bool, 2u> shown, ComPtr<ID3D11ShaderResourceView> &view) {
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height);
    for (UINT y = 0u; y < height; ++y) {
      const int line = line_of(y);
      for (UINT x = 0u; x < width; ++x) {
        auto &pixel = pixels[static_cast<std::size_t>(y) * width + x];
        pixel = image_pixels[static_cast<std::size_t>(std::uint64_t(y) * image_height / height) * image_width +
                             static_cast<std::size_t>(std::uint64_t(x) * image_width / width)];
        if (y >= rows_top && y < rows_top + rows && x >= plate_left && x < plate_right) {
          pixel = 0xff202020u;
        }
        if (line >= 0 && shown[static_cast<std::size_t>(line)] && on_bar(x)) {
          pixel = 0xffffffffu;
        }
      }
    }
    return texture(pixels, view);
  };
  // The helper's picture of its text: premultiplied white, alpha is coverage.
  ComPtr<ID3D11ShaderResourceView> coverage;
  {
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height, 0u);
    for (UINT y = 0u; y < height; ++y) {
      for (UINT x = 0u; x < width; ++x) {
        if (line_of(y) >= 0 && on_bar(x)) {
          pixels[static_cast<std::size_t>(y) * width + x] = 0xffffffffu;
        }
      }
    }
    ASSERT_TRUE(texture(pixels, coverage));
  }
  ComPtr<ID3D11ShaderResourceView> both, first_only, none;
  ASSERT_TRUE(picture({true, true}, both));
  ASSERT_TRUE(picture({true, false}, first_only));
  ASSERT_TRUE(picture({false, false}, none));

  const auto words_of = [&](ID3D11ShaderResourceView *view, UINT &texture_width, UINT &texture_height) {
    std::vector<std::uint32_t> out;
    texture_width = texture_height = 0u;
    if (!view) {
      return out;
    }
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    D3D11_MAPPED_SUBRESOURCE mapped {};
    ComPtr<ID3D11Buffer> buffer;
    if (SUCCEEDED(resource.As(&buffer))) {
      D3D11_BUFFER_DESC desc {};
      buffer->GetDesc(&desc);
      const auto bytes = desc.ByteWidth;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags = 0u;
      desc.StructureByteStride = 0u;
      ComPtr<ID3D11Buffer> staging;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &staging))) {
        return out;
      }
      context->CopyResource(staging.Get(), buffer.Get());
      if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        return out;
      }
      out.resize(bytes / 4u);
      std::memcpy(out.data(), mapped.pData, bytes);
      context->Unmap(staging.Get(), 0u);
      return out;
    }
    ComPtr<ID3D11Texture2D> source, staging;
    if (FAILED(resource.As(&source))) {
      return out;
    }
    D3D11_TEXTURE2D_DESC desc {};
    source->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_R32_UINT) {
      return out;
    }
    texture_width = desc.Width;
    texture_height = desc.Height;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0u;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) {
      return out;
    }
    context->CopyResource(staging.Get(), source.Get());
    if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
      return out;
    }
    out.resize(static_cast<std::size_t>(desc.Width) * desc.Height);
    for (UINT y = 0u; y < desc.Height; ++y) {
      std::memcpy(out.data() + static_cast<std::size_t>(y) * desc.Width, static_cast<const std::uint8_t *>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch, static_cast<std::size_t>(desc.Width) * 4u);
    }
    context->Unmap(staging.Get(), 0u);
    return out;
  };

  const auto assets = std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / "assets";
  models::video_depth_estimator estimator {
    device, context, assets, config::video_t::sbs_t {.volume = true}, video::host_sbs_v2_depth_model()
  };
  ASSERT_TRUE(estimator.is_valid());
  namespace host = platf::dxgi::host_sbs_pipeline;
  host::pass_t pass;
  models::text_protection_configuration_t config;
  config.shader_root = (assets / "shaders" / "directx").string();
  auto programs = host::prepare_subtitle_programs(estimator, device.Get(), config);
  ASSERT_TRUE(programs.ready) << programs.error;
  pass.adopt(std::move(programs));
  const auto sampler_desc = host::sampler_desc();
  ComPtr<ID3D11SamplerState> sampler;
  ASSERT_TRUE(SUCCEEDED(device->CreateSamplerState(&sampler_desc, &sampler)));
  ASSERT_TRUE(SUCCEEDED(pass.upload_geometry(device.Get(), context.Get(), *host::geometry_constants(1.0f, 1.0f))));
  const auto wait_until_reusable = [&]() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    do {
      if (estimator.can_accept_frame()) {
        return true;
      }
      if (estimator.has_terminal_failure()) {
        return false;
      }
      std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
  };
  const auto wait_for_receipt = [&](const models::depth_observation_views_t &publication) -> std::optional<receipt::receipt_t> {
    context->Flush();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    do {
      const auto batch = estimator.poll_publication_receipts();
      if (batch.failed) {
        return std::nullopt;
      }
      if (batch.current_publication && receipt::matches_publication(*batch.current_publication, publication.publication)) {
        return batch.current_publication;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds {1});
    } while (std::chrono::steady_clock::now() < deadline);
    return std::nullopt;
  };

  // What one observation published of its text.
  struct seen_t {
    std::array<std::size_t, 2u> on_line {};
    std::size_t elsewhere = 0u;
    std::vector<std::uint32_t> identity;
    UINT matte_width = 0u, matte_height = 0u;
    models::depth_step_result_t result;
    std::optional<receipt::receipt_t> receipt;
  };
  std::uint64_t frame_id = 0x10000a000ull, clock_us = 0x200040000ull;
  std::optional<receipt::receipt_t> owner;
  models::depth_step_result_t baseline;
  // `text_end`: the last row the helper's text is current in; zero when it gives nothing.
  const auto observe = [&](ID3D11ShaderResourceView *input, UINT text_end, bool offered, seen_t &seen) {
    ++frame_id;
    clock_us += 100000u;
    ASSERT_TRUE(wait_until_reusable());
    const auto request = offered ?
                           models::make_gpu_adaptive_request(frame_id, true, &*owner, baseline.observation.publication, clock_us) :
                           models::gpu_adaptive_reuse_request {.observation_timestamp_us = clock_us};
    models::given_text_mask_t given;
    bool called = false;
    if (text_end != 0u) {
      given = {
        .coverage = coverage.Get(),
        .rect = {0.0f, 0.0f, 1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height)},
        .top = rows_top,
        .rows = rows,
        .text_first = lines[0][0],
        .text_end = text_end,
        .sdr_white = 0.0f,
        .separate = [&](ID3D11ShaderResourceView *visible, const models::depth_input_region_t &region) -> ID3D11ShaderResourceView * {
          EXPECT_NE(visible, nullptr);
          EXPECT_EQ(region.width(), width);
          EXPECT_EQ(region.height(), height);
          EXPECT_FALSE(called);
          called = true;
          // Exercise the optional pass declining the frame. The original matte must survive.
          return nullptr;
        },
      };
    }
    const auto submitted = estimator.estimate_depth(input, models::input_color_space::srgb, frame_id, false, {}, models::depth_optional_work_mode_e::ordinary, request, 1u, &given);
    EXPECT_EQ(called, text_end != 0u);
    ASSERT_NE(submitted.submission.inference_enqueued, submitted.submission.gpu_undecided_transaction_enqueued);
    EXPECT_EQ(submitted.submission.gpu_undecided_transaction_enqueued, offered) << "text does not decide about depth";
    EXPECT_FALSE(submitted.submission.text_mask_inference_enqueued) << "the mask network does not run for a frame whose text is given";
    EXPECT_TRUE(submitted.submission.given_text_mask_taken) << "also an empty mask is taken";
    seen = {};
    seen.result = estimator.finish_pending_depth_for_evaluation();
    baseline = seen.result;
    ASSERT_TRUE(seen.result.observation.completed_frame_valid);
    ASSERT_FALSE(seen.result.observation.subtitle_work_suppressed);
    seen.receipt = wait_for_receipt(seen.result.observation);
    ASSERT_TRUE(seen.receipt);
    owner = seen.receipt;
    UINT unused_width = 0u, unused_height = 0u;
    seen.identity = words_of(seen.result.observation.text_identity.Get(), unused_width, unused_height);
    const auto &observation = seen.result.observation;
    const auto matte = words_of(observation.text_matte.Get(), seen.matte_width, seen.matte_height);
    // The helper publishes only [192,336). Verify that the ordinary Host pass maps the
    // very same ink into full-picture depth coordinates, including on depth reuse.
    const auto constants = host::subtitle_constants(true, models::input_color_space::srgb, observation.input_region);
    ASSERT_TRUE(SUCCEEDED(pass.upload_subtitle_constants(device.Get(), context.Get(), constants)));
    const auto inputs = host::subtitle_inputs(observation);
    auto draw = pass.command({.sampler = sampler.Get()}, {input, observation.final_parallax(), observation.v2_state.Get()}, &inputs);
    const auto grid = pass.prepare_group_field(context.Get(), draw, constants, inputs);
    ASSERT_TRUE(grid.groups && grid.coverage && draw.eye_field);
    // The borrowed row view names only this crop, even when a populated
    // frame is immediately followed by a helper with no visible glyphs.
    const auto rows = models::host_sbs_eye_field::companion(draw.eye_field);
    ASSERT_TRUE(rows);
    D3D11_SHADER_RESOURCE_VIEW_DESC row_desc {};
    rows->GetDesc(&row_desc);
    ASSERT_EQ(row_desc.Buffer.NumElements, height);
    const auto scratch = words_of(rows.Get(), unused_width, unused_height);
    ASSERT_GE(scratch.size(), row_desc.Buffer.FirstElement + height);
    std::vector<std::uint32_t> expected_rows(height);
    const auto bits = words_of(grid.coverage, unused_width, unused_height);
    ASSERT_EQ(bits.size(), grid.columns * grid.rows);
    std::vector<std::uint32_t> expected(bits.size());
    const auto content = observation.field_content;
    for (UINT row = 0u; row < seen.matte_height; ++row) {
      const int line = line_of(seen.result.observation.text_rows_top + row);
      for (UINT x = 0u; x < seen.matte_width; ++x) {
        if (matte[static_cast<std::size_t>(row) * seen.matte_width + x] == 1u) {
          expected_rows[observation.text_rows_top + row] = 1u;
          const UINT dx = content.left + (2u * x + 1u) * content.width() / (2u * width);
          const UINT dy = content.top + (2u * (row + rows_top) + 1u) * content.height() / (2u * height);
          expected[(dy / 4u) * grid.columns + dx / 4u] |= 1u << (4u * (dy % 4u) + dx % 4u);
          ++(line >= 0 && on_bar(x) ? seen.on_line[static_cast<std::size_t>(line)] : seen.elsewhere);
        }
      }
    }
    EXPECT_EQ(bits, expected);
    for (UINT y = 0u; y < height; ++y) {
      EXPECT_EQ(scratch[row_desc.Buffer.FirstElement + y], expected_rows[y]) << "row " << y;
    }
  };
  const auto held = [](const seen_t &seen) {
    return seen.identity.size() == v2::text_identity_word_count && seen.identity[26] && seen.identity[27];
  };

  // The first line is on screen. A few fresh observations are allowed for the depth and its
  // camera to settle; the matte itself is the frame's from the first one.
  seen_t seen;
  bool acquired = false;
  for (unsigned attempt = 0u; attempt < 8u && !acquired; ++attempt) {
    observe(first_only.Get(), lines[0][1], false, seen);
    ASSERT_FALSE(HasFatalFailure());
    acquired = held(seen);
  }
  ASSERT_TRUE(acquired) << "the helper's text must be held at its plane";
  EXPECT_EQ(seen.on_line[0u], bar_pixels_per_line);
  EXPECT_EQ(seen.on_line[1u], 0u) << "the second line is not current in the helper's picture";
  EXPECT_EQ(seen.elsewhere, 0u);
  EXPECT_EQ(seen.matte_width, width);
  EXPECT_EQ(seen.matte_height, rows) << "the matte covers the text's rows, not the bottom band";
  EXPECT_EQ(seen.result.observation.text_rows_top, rows_top);
  EXPECT_EQ(seen.result.observation.text_rows_given, rows);
  ASSERT_EQ(seen.identity.size(), v2::text_identity_word_count);
  EXPECT_EQ(seen.identity[2u], 1u);
  EXPECT_EQ(seen.identity[10u], rows_top);
  EXPECT_EQ(seen.identity[11u], rows);
  EXPECT_EQ(seen.receipt->depth, receipt::depth_disposition_e::infer);
  EXPECT_TRUE(seen.receipt->subtitle_is_current());
  EXPECT_EQ(seen.receipt->subtitle, receipt::subtitle_disposition_e::abstention) << "the mask network did not run";
  EXPECT_TRUE(seen.receipt->text_protected);
  const auto first_owner = *seen.receipt;

  // The second line appears on a frame that is offered the kept depth. Whichever way the GPU
  // decides, the text is this frame's: both lines are protected at once.
  observe(both.Get(), lines[1][1], true, seen);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_EQ(seen.on_line[0u], bar_pixels_per_line);
  EXPECT_EQ(seen.on_line[1u], bar_pixels_per_line);
  EXPECT_EQ(seen.elsewhere, 0u);
  EXPECT_TRUE(held(seen));
  EXPECT_TRUE(seen.receipt->subtitle_is_current());
  EXPECT_EQ(seen.receipt->subtitle_frame_id, frame_id);
  EXPECT_TRUE(seen.receipt->text_protected);
  const auto identity_clock = static_cast<std::uint64_t>(seen.identity[20u]) | (static_cast<std::uint64_t>(seen.identity[21u]) << 32u);
  if (seen.receipt->depth == receipt::depth_disposition_e::reuse) {
    EXPECT_EQ(seen.receipt->depth_owner_frame_id, first_owner.depth_owner_frame_id);
    EXPECT_EQ(identity_clock, first_owner.depth_owner_timestamp_us) << "observed against the kept depth";
  } else {
    EXPECT_EQ(identity_clock, clock_us);
  }
  RecordProperty("second_line_depth", seen.receipt->depth == receipt::depth_disposition_e::reuse ? "kept" : "inferred");

  // The game hides its dialogue without drawing anything: the helper still reports both lines,
  // the picture shows neither, and nothing is protected.
  observe(none.Get(), lines[1][1], true, seen);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_EQ(seen.on_line[0u] + seen.on_line[1u] + seen.elsewhere, 0u);
  EXPECT_FALSE(held(seen));
  EXPECT_EQ(seen.identity[2u], 1u) << "the empty mask is still this frame's";
  EXPECT_FALSE(seen.receipt->text_protected);


  // The helper gives nothing: the frame's mask is an empty one over the rows the last mask
  // covered. Its records say there is no text, and the host does not look for any.
  observe(both.Get(), 0u, true, seen);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_EQ(seen.on_line[0u] + seen.on_line[1u] + seen.elsewhere, 0u);
  EXPECT_EQ(seen.identity[2u], 1u) << "an empty mask is a mask";
  EXPECT_EQ(seen.identity[10u], rows_top);
  EXPECT_EQ(seen.identity[11u], rows);
  EXPECT_EQ(seen.matte_height, rows);
  EXPECT_EQ(seen.result.observation.text_rows_top, rows_top) << "the planes keep their rows while lines come and go";
  EXPECT_EQ(seen.result.observation.text_rows_given, rows);
  EXPECT_FALSE(held(seen));
  EXPECT_EQ(seen.receipt->subtitle, receipt::subtitle_disposition_e::abstention);
  EXPECT_FALSE(seen.receipt->text_protected);

  // The next line is protected on its first frame, on the same planes.
  observe(first_only.Get(), lines[0][1], true, seen);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_EQ(seen.on_line[0u], bar_pixels_per_line);
  EXPECT_EQ(seen.on_line[1u] + seen.elsewhere, 0u);
  EXPECT_TRUE(held(seen));
  EXPECT_TRUE(seen.receipt->text_protected);

  // Establish the independent Game pad protocol first. A Volume edit on
  // this paused scene must keep raw depth and still publish fresh text.
  estimator.set_pop_strength(2.8f, .8f, true, 100);
  observe(first_only.Get(), lines[0][1], false, seen);
  ASSERT_FALSE(HasFatalFailure());
  const auto paused_owner = seen.receipt->depth_owner_frame_id;
  for (const int volume : {350, 0, 100}) {
    estimator.set_pop_strength(2.8f, .8f, true, volume);
    observe(first_only.Get(), lines[0][1], true, seen);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(seen.receipt->depth, receipt::depth_disposition_e::reuse);
    EXPECT_EQ(seen.receipt->depth_owner_frame_id, paused_owner);
    EXPECT_EQ(seen.result.observation.parallax_v2_volume_percent, volume);
    EXPECT_EQ(seen.receipt->subtitle_frame_id, frame_id);
    EXPECT_TRUE(seen.receipt->text_protected);
    EXPECT_EQ(seen.on_line[0], bar_pixels_per_line);
    EXPECT_EQ(seen.on_line[1] + seen.elsewhere, 0u);
  }
}
