/**
 * @file src/sbs_bench_harness.cpp
 * @brief Headless frame-fed SBS benchmark harness (see sbs_bench_harness.h).
 *
 * Retains the headless orchestration and D3D11 resources needed for fixed frame directories,
 * while recording the SBS draw through the same record_host_sbs_v2_draw path as the live host.
 * Output PNGs are scored by tools/sbsbench/sbsbench.py. Windows-only (the estimator + shaders
 * are D3D11/TensorRT).
 */
#include "offline_frame_transport.h"
#include "sbs_bench_harness.h"
#include "sbs_bench_harness_internal.h"
#include "model_manager.h"

// standard includes
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// platform includes
#include <d3d11.h>
#include <d3dcompiler.h>
#include "sbs_bench_readback.h"
#include <wincodec.h>
#include <wrl/client.h>
#include <nlohmann/json.hpp>

// local includes
#include "config.h"
#include "depth_coordinate_v2.h"
#include "generated/sbs_adaptive_state_contract.h"
#include "host_sbs/eye_field.h"
#include "host_sbs/gpu_trace.h"
#include "host_sbs/observation_timeline.h"
#include "host_sbs/resolution.h"
#include "host_sbs/shader_cache.h"
#include "host_sbs/subtitle_render.h"
#include "host_sbs/v2_geometry.h"
#include "logging.h"
#include "offline_sbs_digest.h"
#include "offline_sbs_filesystem.h"
#include "offline_sbs_wire_contract.h"
#include "offline_sbs_worker.h"
#include "platform/windows/host_sbs_pipeline.h"
#include "platform/windows/host_sbs_v2_renderer.h"
#include "prod_zipdepth_convex2x.h"
#include "host_sbs/text_groups.h"
#include "host_sbs/text_protection.h"
#include "sbs_bench_subtitle_qualification.h"
#include "sbs_perf.h"
#include "stereo_depth.h"
#include "video.h"
#include "video_depth_estimator.h"

#ifndef SUNSHINE_SHADERS_DIR
  #define SUNSHINE_SHADERS_DIR SUNSHINE_ASSETS_DIR "/shaders/directx"
#endif

using Microsoft::WRL::ComPtr;
using namespace std::literals;

namespace sbs_bench {

  namespace fs = std::filesystem;
  namespace host_pass = platf::dxgi::host_sbs_pipeline;

  namespace {

    // The layout of contract.json. The adaptive replay and its force-infer control are private
    // runs with numbers of their own, so that neither is ever taken for an ordinary evaluation.
    constexpr unsigned evaluation_contract_schema = 26u;
    constexpr auto scene_sample_policy = "clamp centre then apply warp_taps_<frame-id>.bin (TAP2)";
    constexpr unsigned adaptive_replay_contract_schema = 33u;
    constexpr unsigned adaptive_control_contract_schema = 34u;
    constexpr std::string_view convex2x_diagnostics_filename =
      "prod_zipdepth_convex2x_diagnostics.json";

    struct rgba_image {
      UINT w = 0, h = 0;
      std::vector<uint8_t> bgra;  // tightly packed B,G,R,A rows, top-to-bottom
    };

    struct scrgb_image {
      UINT w = 0, h = 0;
      // R16G16B16A16_FLOAT rows, top-to-bottom. PFM stores RGB float32 rows bottom-to-top;
      // loading into the live texture format once keeps the actual SBS path unchanged.
      std::vector<uint16_t> rgba16;
    };

    using offline_sbs::sha256_hex;

    std::string sha256_file_hex(const fs::path &path) {
      std::ifstream stream(path, std::ios::binary);
      if (!stream) {
        return {};
      }
      std::ostringstream bytes;
      bytes << stream.rdbuf();
      if (!stream.good() && !stream.eof()) {
        return {};
      }
      return sha256_hex(bytes.str());
    }

    bool read_file_snapshot(const fs::path &path, std::string &bytes) {
      std::ifstream stream(path, std::ios::binary | std::ios::ate);
      if (!stream) {
        return false;
      }
      const auto end = static_cast<std::streamoff>(stream.tellg());
      if (end <= 0 ||
          static_cast<std::uintmax_t>(end) >
            std::numeric_limits<std::size_t>::max() ||
          static_cast<std::uintmax_t>(end) >
            static_cast<std::uintmax_t>(
              std::numeric_limits<std::streamsize>::max()
            )) {
        return false;
      }
      bytes.resize(static_cast<std::size_t>(end));
      stream.seekg(0, std::ios::beg);
      if (!stream ||
          !stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
        bytes.clear();
        return false;
      }
      char trailing = 0;
      if (stream.read(&trailing, 1) || !stream.eof()) {
        bytes.clear();
        return false;
      }
      return true;
    }

    uint16_t float_to_half(float value) {
      uint32_t bits;
      std::memcpy(&bits, &value, sizeof(bits));
      const uint32_t sign = (bits >> 16) & 0x8000u;
      int exp = (int) ((bits >> 23) & 0xffu) - 127 + 15;
      uint32_t mant = bits & 0x7fffffu;
      if (exp <= 0) {
        if (exp < -10) {
          return (uint16_t) sign;
        }
        mant = (mant | 0x800000u) >> (1 - exp);
        return (uint16_t) (sign | ((mant + 0x1000u) >> 13));
      }
      if (exp >= 31) {
        return (uint16_t) (sign | 0x7c00u);
      }
      mant += 0x1000u;
      if (mant & 0x800000u) {
        mant = 0;
        if (++exp >= 31) {
          return (uint16_t) (sign | 0x7c00u);
        }
      }
      return (uint16_t) (sign | ((uint32_t) exp << 10) | (mant >> 13));
    }

    // Every file the harness publishes is durable.
    template<class Writer>
    bool publish_file_atomically(const fs::path &final_path, Writer &&writer) {
      std::string error;
      return offline_sbs::safe_filesystem::publish_file_atomically(
        final_path, std::forward<Writer>(writer), offline_sbs::safe_filesystem::publication_e::durable, error
      );
    }

    bool publish_bytes_atomically(const fs::path &path, const std::string_view bytes) {
      std::string error;
      return offline_sbs::safe_filesystem::publish_bytes_atomically(
        path, bytes, offline_sbs::safe_filesystem::publication_e::durable, error
      );
    }

    bool publish_json_atomically(const fs::path &path,
                                 const nlohmann::ordered_json &value) {
      return publish_bytes_atomically(path, value.dump(2) + "\n");
    }

    std::string follow_frame_id(std::size_t sequence) {
      char id[16];
      snprintf(id, sizeof(id), "%010zu", sequence);
      return id;
    }

    std::string follow_frame_filename(std::size_t sequence, std::string_view format) {
      return "frame_" + follow_frame_id(sequence) + "." + std::string(format);
    }

    template<class Item>
    class ordered_single_slot_pipeline_t {
    public:
      using consumer_t =
        std::function<void(Item &&, const std::atomic_bool &)>;

      explicit ordered_single_slot_pipeline_t(consumer_t consumer):
          consumer_(std::move(consumer)) {
        // Start only after every synchronization member has been constructed.
        thread_ = std::thread([this] {
            run();
          });
      }

      ordered_single_slot_pipeline_t(
        const ordered_single_slot_pipeline_t &
      ) = delete;
      ordered_single_slot_pipeline_t &operator=(
        const ordered_single_slot_pipeline_t &
      ) = delete;

      ~ordered_single_slot_pipeline_t() {
        abort();
      }

      void submit(Item item) {
        std::unique_lock lock(mutex_);
        if (!condition_.wait_for(
              lock,
              std::chrono::minutes(5),
              [&] {
                return error_ ||
                       stopping_.load(std::memory_order_acquire) ||
                       (!active_ && !pending_);
              }
            )) {
          throw std::runtime_error(
            "timed out waiting for the ordered post-render slot"
          );
        }
        rethrow_locked();
        if (stopping_.load(std::memory_order_relaxed) || input_finished_) {
          throw std::runtime_error(
            "ordered post-render pipeline is not accepting frames"
          );
        }
        pending_.emplace(std::move(item));
        condition_.notify_all();
      }

      void finish() {
        {
          std::lock_guard lock(mutex_);
          input_finished_ = true;
          condition_.notify_all();
        }
        if (thread_.joinable()) {
          thread_.join();
        }
        std::lock_guard lock(mutex_);
        rethrow_locked();
        if (pending_ || active_) {
          throw std::runtime_error(
            "ordered post-render pipeline did not drain"
          );
        }
      }

      void abort() noexcept {
        stopping_.store(true, std::memory_order_release);
        {
          std::lock_guard lock(mutex_);
          pending_.reset();
          condition_.notify_all();
        }
        if (thread_.joinable()) {
          thread_.join();
        }
      }

    private:
      void rethrow_locked() const {
        if (error_) {
          std::rethrow_exception(error_);
        }
      }

      void run() noexcept {
        for (;;) {
          std::optional<Item> item;
          {
            std::unique_lock lock(mutex_);
            condition_.wait(lock, [&] {
              return stopping_.load(std::memory_order_acquire) || pending_ ||
                     input_finished_;
            });
            if (stopping_.load(std::memory_order_relaxed)) {
              return;
            }
            if (!pending_) {
              return;
            }
            item.emplace(std::move(*pending_));
            pending_.reset();
            active_ = true;
          }
          try {
            consumer_(std::move(*item), stopping_);
          } catch (...) {
            std::lock_guard lock(mutex_);
            error_ = std::current_exception();
            active_ = false;
            stopping_.store(true, std::memory_order_release);
            condition_.notify_all();
            return;
          }
          {
            std::lock_guard lock(mutex_);
            active_ = false;
            condition_.notify_all();
          }
        }
      }

      consumer_t consumer_;
      std::thread thread_;
      mutable std::mutex mutex_;
      std::condition_variable condition_;
      std::optional<Item> pending_;
      std::exception_ptr error_;
      std::atomic_bool stopping_ {false};
      bool active_ = false;
      bool input_finished_ = false;
    };

    // ---- WIC PNG load/save (32bpp BGRA, matching the SDR B8G8R8A8_UNORM pipeline) ----

    ComPtr<IWICImagingFactory> g_wic;

    bool wic_init() {
      if (g_wic) {
        return true;
      }
      if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        // Already initialized on this thread with another mode is fine.
      }
      return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_wic)));
    }

    bool decode_wic_bgra(IWICBitmapDecoder *dec, rgba_image &out) {
      if (!dec) {
        return false;
      }
      ComPtr<IWICBitmapFrameDecode> frame;
      if (FAILED(dec->GetFrame(0, &frame))) {
        return false;
      }
      ComPtr<IWICFormatConverter> conv;
      if (FAILED(g_wic->CreateFormatConverter(&conv))) {
        return false;
      }
      if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
      }
      rgba_image decoded;
      if (FAILED(conv->GetSize(&decoded.w, &decoded.h)) ||
          decoded.w == 0u || decoded.h == 0u ||
          decoded.w > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
          decoded.h > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
        return false;
      }
      const std::uint64_t byte_count =
        static_cast<std::uint64_t>(decoded.w) * decoded.h * 4u;
      if (byte_count > std::numeric_limits<UINT>::max()) {
        return false;
      }
      decoded.bgra.resize(static_cast<std::size_t>(byte_count));
      if (FAILED(conv->CopyPixels(
            nullptr,
            decoded.w * 4u,
            static_cast<UINT>(decoded.bgra.size()),
            decoded.bgra.data()
          ))) {
        return false;
      }
      out = std::move(decoded);
      return true;
    }

    bool load_png(const fs::path &path, rgba_image &out) {
      ComPtr<IWICBitmapDecoder> dec;
      if (FAILED(g_wic->CreateDecoderFromFilename(
            path.wstring().c_str(),
            nullptr,
            GENERIC_READ,
            WICDecodeMetadataCacheOnDemand,
            &dec
          ))) {
        return false;
      }
      return decode_wic_bgra(dec.Get(), out);
    }

    // The exact bytes that are hashed as a qualification's source.
    bool load_png(std::string_view bytes, rgba_image &out) {
      if (bytes.empty() || bytes.size() > std::numeric_limits<DWORD>::max()) {
        return false;
      }
      ComPtr<IWICStream> stream;
      ComPtr<IWICBitmapDecoder> dec;
      if (FAILED(g_wic->CreateStream(&stream)) ||
          FAILED(stream->InitializeFromMemory(
            reinterpret_cast<BYTE *>(const_cast<char *>(bytes.data())),
            static_cast<DWORD>(bytes.size())
          )) ||
          FAILED(g_wic->CreateDecoderFromStream(
            stream.Get(),
            nullptr,
            WICDecodeMetadataCacheOnLoad,
            &dec
          ))) {
        return false;
      }
      // WIC detects formats itself, so a renamed JPEG would pass for a PNG.
      GUID container {};
      if (dec->GetContainerFormat(&container) != S_OK || !IsEqualGUID(container, GUID_ContainerFormatPng)) {
        return false;
      }
      return decode_wic_bgra(dec.Get(), out);
    }

    bool save_wic_png(const fs::path &path, UINT w, UINT h, const WICPixelFormatGUID &expected,
                      UINT bytes_per_pixel, const void *pixels, size_t size) {
      const auto stride = static_cast<uint64_t>(w) * bytes_per_pixel;
      if (!g_wic || !w || !h || stride > UINT_MAX || size > UINT_MAX || stride * h != size) {
        return false;
      }
      return publish_file_atomically(path, [&](const fs::path &temporary) {
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> enc;
        ComPtr<IWICBitmapFrameEncode> frame;
        ComPtr<IPropertyBag2> props;
        WICPixelFormatGUID format = expected;
        // WIC may substitute a different format even when SetPixelFormat succeeds.
        return SUCCEEDED(g_wic->CreateStream(&stream)) &&
               SUCCEEDED(stream->InitializeFromFilename(temporary.c_str(), GENERIC_WRITE)) &&
               SUCCEEDED(g_wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
               SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
               SUCCEEDED(enc->CreateNewFrame(&frame, &props)) &&
               SUCCEEDED(frame->Initialize(props.Get())) &&
               SUCCEEDED(frame->SetSize(w, h)) &&
               SUCCEEDED(frame->SetPixelFormat(&format)) && IsEqualGUID(format, expected) &&
               SUCCEEDED(frame->WritePixels(h, static_cast<UINT>(stride), static_cast<UINT>(size),
                                            const_cast<BYTE *>(static_cast<const BYTE *>(pixels)))) &&
               SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
      });
    }

    bool save_png(const fs::path &path, UINT w, UINT h, const std::vector<uint8_t> &bgra) {
      return save_wic_png(path, w, h, GUID_WICPixelFormat32bppBGRA, 4, bgra.data(), bgra.size());
    }

    bool save_gray16_png(const fs::path &path, UINT w, UINT h, const std::vector<uint16_t> &gray) {
      return save_wic_png(path, w, h, GUID_WICPixelFormat16bppGray, 2, gray.data(), gray.size() * sizeof(uint16_t));
    }

    // Read back a harness-only B8G8R8A8 diagnostic target without coupling it to the stream's
    // SDR/HDR format.
    bool dump_bgra8_texture(ID3D11Device *dev, ID3D11DeviceContext *ctx,
                            ID3D11Texture2D *texture, const fs::path &path,
                            ComPtr<ID3D11Texture2D> &stage_cache) {
      D3D11_TEXTURE2D_DESC desc {};
      if (texture) {
        texture->GetDesc(&desc);
      }
      return save_png(path, desc.Width, desc.Height,
                      readback::texels<uint8_t>(dev, ctx, texture, DXGI_FORMAT_B8G8R8A8_UNORM, stage_cache));
    }

    bool write_floats(const fs::path &path, const std::vector<float> &values) {
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char *>(values.data()), static_cast<std::streamsize>(values.size() * sizeof(float)));
      out.close();
      return !values.empty() && out.good();
    }

    // Preserve a float texture without quantization, its channels side by side. Windows/D3D11
    // targets are little-endian, matching the declared float32-le dtype.
    bool dump_float_texture(ID3D11Device *dev, ID3D11DeviceContext *ctx,
                            ID3D11Texture2D *texture, const DXGI_FORMAT format, const fs::path &path,
                            ComPtr<ID3D11Texture2D> &stage_cache) {
      return write_floats(path, readback::texels<float>(dev, ctx, texture, format, stage_cache));
    }

    // The centre map remains the geometric correspondence. Keep the
    // additional scene samples in ordered, sparse row-major lists. The evaluator
    // fetches their colours from the authenticated source, never from SBS.
    struct scene_taps_t {
      // TAP2 wire order. Each count follows the frame ID in the same order.
      static constexpr std::array entries {
        "left_tap_ps", "right_tap_ps", "soft_tap_ps",
        "upper_center_ps", "upper_left_ps", "upper_right_ps",
        "lower_center_ps", "lower_left_ps", "lower_right_ps", "cubic_tap_ps"
      };
      std::array<ComPtr<ID3D11PixelShader>, entries.size()> programs;
      ComPtr<ID3D11Texture2D> texture, staging;
      ComPtr<ID3D11RenderTargetView> target;

      bool resize(ID3D11Device *device, D3D11_TEXTURE2D_DESC desc) {
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)) &&
               SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target));
      }

      bool capture(ID3D11Device *device, ID3D11DeviceContext *context,
                   platf::dxgi::host_sbs_v2_draw_command_t draw,
                   const fs::path &directory, const std::string &id) {
        std::uint64_t frame {};
        const auto [end, ec] = std::from_chars(id.data(), id.data() + id.size(), frame);
        if (ec != std::errc {} || end != id.data() + id.size() || !draw.soft_edges || !texture || !target) return false;
        D3D11_TEXTURE2D_DESC desc {};
        texture->GetDesc(&desc);
        if (!desc.Width || (desc.Width & 1u) || !desc.Height ||
            std::uint64_t {desc.Width} * desc.Height > UINT32_MAX) return false;
        std::array<std::uint32_t, 5 + entries.size()> header {
          0x32504154u, desc.Width, desc.Height, static_cast<std::uint32_t>(frame),
          static_cast<std::uint32_t>(frame >> 32u)
        };
        static_assert(std::endian::native == std::endian::little && sizeof(header) == 60);
        struct sample_t {
          std::uint32_t pixel;
          float u, v, weight;
        };
        static_assert(sizeof(sample_t) == 16);
        return publish_file_atomically(directory / ("warp_taps_" + id + ".bin"), [&](const fs::path &temporary) {
          std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
          if (!out.write(reinterpret_cast<const char *>(header.data()), sizeof(header))) return false;
          // The cubic pass may cover most of a large picture. Keep only a row
          // of records in memory, then fill in the ten counts before publication.
          std::vector<sample_t> samples;
          samples.reserve(desc.Width);
          draw.render_targets[0] = target.Get();
          for (std::size_t kind = 0; kind < programs.size(); ++kind) {
            draw.pixel_shader = programs[kind].Get();
            if (!platf::dxgi::record_host_sbs_v2_draw(context, draw) ||
                !readback::queue_copy(device, context, texture.Get(), desc, staging)) return false;
            const readback::mapped_read_t mapped {context, staging.Get(), desc.Width * 4u * sizeof(float)};
            if (!mapped) return false;
            for (UINT y = 0; y < desc.Height; ++y) {
              const auto *row = reinterpret_cast<const float *>(
                static_cast<const std::byte *>(mapped.pData) + std::size_t(y) * mapped.RowPitch);
              samples.clear();
              for (UINT x = 0; x < desc.Width; ++x, row += 4) {
                if (row[2] == 0.0f) continue;
                if (!(row[0] >= 0.0f && row[0] <= 1.0f && row[1] >= 0.0f && row[1] <= 1.0f &&
                      row[2] > 0.0f && row[2] <= 1.0f)) return false;
                samples.push_back({y * desc.Width + x, row[0], row[1], row[2]});
              }
              if (samples.empty()) continue;
              if (!out.write(reinterpret_cast<const char *>(samples.data()),
                             static_cast<std::streamsize>(samples.size() * sizeof(sample_t)))) return false;
              header[5 + kind] += static_cast<std::uint32_t>(samples.size());
            }
          }
          out.seekp(0);
          out.write(reinterpret_cast<const char *>(header.data()), sizeof(header));
          out.close();
          return out.good();
        });
      }
    };

    template<class Value>
    std::string_view bytes_of(const std::vector<Value> &values) {
      return {reinterpret_cast<const char *>(values.data()), values.size() * sizeof(Value)};
    }

    // Write a qualification's texture as it is and describe the file. PNG previews cannot
    // authenticate these fields. Returns the texels, empty on failure.
    template<class Value>
    std::vector<Value> export_native_texture(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11ShaderResourceView *view,
                                             DXGI_FORMAT format, const char *encoding, const fs::path &directory,
                                             const fs::path &relative, std::array<UINT, 4u> rect,
                                             ComPtr<ID3D11Texture2D> &staging, nlohmann::json &output) {
      auto texels = readback::texels<Value>(device, context, view, format, staging);
      const UINT width = rect[2u] - rect[0u], height = rect[3u] - rect[1u];
      const auto bytes = static_cast<std::uint64_t>(width) * height * readback::texel_bytes(format);
      if (texels.empty() || bytes_of(texels).size() != bytes || !publish_bytes_atomically(directory / relative, bytes_of(texels))) {
        return {};
      }
      output = {{"file", relative.generic_string()}, {"sha256", sha256_hex(bytes_of(texels))}, {"size", {width, height}},
                {"source_rect", rect}, {"byte_count", bytes}, {"format", encoding}};
      return texels;
    }

    // Preserve the exact raw model output for stage-by-stage parity checks. Unlike the display
    // PNG, this is not clamped or normalized: it is row-major float32, width*height values.
    bool dump_float_buffer(
      ID3D11Device *dev,
      ID3D11DeviceContext *ctx,
      ID3D11ShaderResourceView *srv,
      const std::size_t element_count,
      const fs::path &path,
      ComPtr<ID3D11Buffer> &stage_cache
    ) {
      auto values = readback::contents<float>(dev, ctx, readback::source_of<ID3D11Buffer>(srv).Get(), stage_cache);
      if (element_count == 0u || values.size() < element_count) {
        return false;
      }
      values.resize(element_count);
      return write_floats(path, values);
    }

    // The evaluator's picture of the network's depth, depth_<frame>.png: 16-bit gray, each picture
    // stretched over its own finite range. A value that is not finite, and a picture without a
    // range, become 0. The values themselves are in raw_<frame>.f32.
    bool dump_raw_model_depth_png(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11ShaderResourceView *srv, int width, int height, const fs::path &path, ComPtr<ID3D11Buffer> &stage_cache) {
      const auto values = readback::contents<float>(dev, ctx, readback::source_of<ID3D11Buffer>(srv).Get(), stage_cache);
      const size_t count = width > 0 && height > 0 ? (size_t) width * height : 0u;
      if (!count || values.size() < count) {
        return false;
      }
      float lo = std::numeric_limits<float>::infinity();
      float hi = -std::numeric_limits<float>::infinity();
      for (size_t i = 0; i < count; i++) {
        const float v = values[i];
        if (std::isfinite(v)) {
          lo = std::min(lo, v);
          hi = std::max(hi, v);
        }
      }
      const float range = hi - lo;
      std::vector<uint16_t> gray(count);
      for (size_t i = 0; i < count; i++) {
        const float raw = values[i];
        float v = (std::isfinite(raw) && range > 0.0f) ? (raw - lo) / range : 0.0f;
        v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
        gray[i] = (uint16_t) (v * 65535.0f + 0.5f);
      }
      return save_gray16_png(path, (UINT) width, (UINT) height, gray);
    }

    using depth_state_words_t = models::depth_coordinate_v2::state_words_t;

    // The depth field's record of one picture, laid out like the v2_state.json of a dump.
    nlohmann::ordered_json depth_state_json(const depth_state_words_t &words) {
      namespace contract = models::depth_coordinate_v2;
      auto named_values = nlohmann::ordered_json::object();
      for (const auto &field : contract::state_fields) {
        auto &value = named_values[std::string {field.name}];
        const auto word = words[contract::state_index(field.word)];
        if (field.gpu_encoding == contract::state_gpu_encoding_e::uint_bits) {
          value = word;
        } else {
          value = std::bit_cast<float>(word);
        }
      }
      return {
        {"schema", contract::v2_state_dump_schema},
        {"source", contract::v2_state_source},
        {"capture", contract::v2_state_capture},
        {"coordinate_contract", {
          {"source_closure_schema", contract::shader_source_closure_schema},
          {"source_compile_flags", contract::shader_source_compile_flags},
          {"source_macro_count", contract::shader_source_macro_count},
          {"source_closure_sha256", contract::shader_source_closure_sha256},
          {"schema", contract::contract_schema},
          {"tag", contract::contract_tag},
          {"state_word_count", contract::state_word_count},
        }},
        {"named_values", std::move(named_values)},
      };
    }

    using adaptive_state_words_t = sbs_adaptive_state::words_t;

    struct post_render_frame_t {
      offline_sbs::raw_frame_header raw_header;
      std::size_t processed_count = 0;
      std::string output_id;
      UINT width = 0;
      UINT height = 0;
      bool hdr = false;
      std::vector<std::uint8_t> bgra;
      std::vector<std::uint16_t> rgba16;
      adaptive_state_words_t adaptive_state {};
    };

    bool valid_adaptive_state_words(const adaptive_state_words_t &words) {
      using sbs_adaptive_state::word_e;
      if (words[sbs_adaptive_state::index(word_e::contract_tag_bits)] !=
          sbs_adaptive_state::contract_tag) {
        return false;
      }
      for (const auto &field : sbs_adaptive_state::fields) {
        const auto word_index = sbs_adaptive_state::index(field.word);
        if (field.name.starts_with("reserved_") &&
            words[word_index] != sbs_adaptive_state::initial_words[word_index]) {
          return false;
        }
        if (field.gpu_encoding == sbs_adaptive_state::gpu_encoding_e::uint_bits) {
          continue;
        }
        if (!std::isfinite(std::bit_cast<float>(
              words[sbs_adaptive_state::index(field.word)]
            ))) {
          return false;
        }
      }
      return
        words[sbs_adaptive_state::index(word_e::empty_raw_count)] <=
          sbs_adaptive_state::counter_max &&
        words[sbs_adaptive_state::index(word_e::collapsed_raw_count)] <=
          sbs_adaptive_state::counter_max;
    }

    bool read_adaptive_state(ID3D11Device *dev, ID3D11DeviceContext *ctx,
                             ID3D11ShaderResourceView *srv,
                             ComPtr<ID3D11Buffer> &stage_cache,
                             adaptive_state_words_t &words);

  }  // namespace

  namespace detail {
    std::optional<resolved_sbs_geometry> resolve_sbs_geometry(
      const std::uint32_t source_width,
      const std::uint32_t source_height,
      const int max_output_width,
      std::string &error
    ) {
      constexpr std::int64_t max_wire_raster_dimension =
        offline_sbs::wire::max_raster_dimension;
      static_assert(
        max_wire_raster_dimension == D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION,
        "offline SBS wire and D3D11 raster bounds must agree"
      );
      error.clear();
      if (source_width == 0 || source_height == 0 ||
          source_width > max_wire_raster_dimension ||
          source_height > max_wire_raster_dimension ||
          max_output_width <= 0) {
        error = "source dimensions or output controls are invalid";
        return std::nullopt;
      }

      // Each eye keeps the source raster; only the packed width cap can shrink it.
      const std::int64_t eye_height_target =
        std::max<std::int64_t>(2, static_cast<std::int64_t>(source_height));
      // Preserve the float aspect/rounding contract used by both rendering and cache metadata;
      // only the integer range used to carry intermediate dimensions is widened.
      const float source_aspect =
        static_cast<float>(source_width) / static_cast<float>(source_height);
      std::int64_t eye_width = static_cast<std::int64_t>(source_width);
      std::int64_t eye_height = eye_height_target;

      if (2 * eye_width > static_cast<std::int64_t>(max_output_width)) {
        const double scale =
          static_cast<double>(max_output_width) / (2.0 * eye_width);
        eye_width = std::max<std::int64_t>(1, max_output_width / 2);
        eye_height = std::max<std::int64_t>(
          2,
          static_cast<std::int64_t>(std::llround(eye_height_target * scale)) & ~1ll
        );
      }

      const std::int64_t sbs_width = 2 * eye_width;
      if (eye_width <= 0 || eye_height <= 0 ||
          sbs_width > max_wire_raster_dimension ||
          eye_height > max_wire_raster_dimension) {
        error =
          "resolved packed SBS geometry " + std::to_string(sbs_width) + "x" +
          std::to_string(eye_height) + " exceeds the authenticated " +
          std::to_string(max_wire_raster_dimension) + "x" +
          std::to_string(max_wire_raster_dimension) + " bound";
        return std::nullopt;
      }

      const float eye_aspect =
        static_cast<float>(eye_width) / static_cast<float>(eye_height);
      return resolved_sbs_geometry {
        .eye_width = static_cast<std::uint32_t>(eye_width),
        .eye_height = static_cast<std::uint32_t>(eye_height),
        .sbs_width = static_cast<std::uint32_t>(sbs_width),
        .sbs_height = static_cast<std::uint32_t>(eye_height),
        .content_scale_x =
          eye_aspect > source_aspect ? source_aspect / eye_aspect : 1.0f,
        .content_scale_y =
          eye_aspect < source_aspect ? eye_aspect / source_aspect : 1.0f,
      };
    }
  }  // namespace detail

  namespace {

    // Whole-clip modes consume the complete append-only state. Slots 16..19 are uint bit
    // patterns, not floats; retaining the raw words prevents counter precision loss and avoids
    // treating a large counter's bit pattern as a NaN. Conversion can queue this copy before its
    // production draw and map it after the later SBS readback has already synchronized the GPU.
    bool queue_adaptive_state_readback(ID3D11Device *dev,
                                       ID3D11DeviceContext *ctx,
                                       ID3D11ShaderResourceView *srv,
                                       ComPtr<ID3D11Buffer> &stage_cache) {
      if (!srv) {
        return false;
      }
      auto buffer = readback::source_of<ID3D11Buffer>(srv);
      if (!buffer) {
        return false;
      }
      D3D11_BUFFER_DESC desc {};
      buffer->GetDesc(&desc);
      if (desc.ByteWidth <
            sbs_adaptive_state::word_count * sizeof(std::uint32_t) ||
          desc.StructureByteStride != 4 * sizeof(float)) {
        return false;
      }
      return readback::queue_copy(dev, ctx, buffer.Get(), desc, stage_cache);
    }

    bool map_adaptive_state_readback(ID3D11DeviceContext *ctx,
                                     ID3D11Buffer *stage,
                                     adaptive_state_words_t &words) {
      if (!stage) {
        return false;
      }
      D3D11_BUFFER_DESC desc {};
      stage->GetDesc(&desc);
      if (desc.ByteWidth < words.size() * sizeof(std::uint32_t) ||
          desc.Usage != D3D11_USAGE_STAGING ||
          (desc.CPUAccessFlags & D3D11_CPU_ACCESS_READ) == 0u) {
        return false;
      }
      readback::mapped_read_t mapped {ctx, stage};
      if (!mapped) {
        return false;
      }
      std::memcpy(words.data(), mapped.pData, words.size() * sizeof(std::uint32_t));
      mapped.unmap();
      return valid_adaptive_state_words(words);
    }

    bool read_adaptive_state(ID3D11Device *dev, ID3D11DeviceContext *ctx,
                             ID3D11ShaderResourceView *srv,
                             ComPtr<ID3D11Buffer> &stage_cache,
                             adaptive_state_words_t &words) {
      return queue_adaptive_state_readback(dev, ctx, srv, stage_cache) &&
             map_adaptive_state_readback(ctx, stage_cache.Get(), words);
    }

    bool read_gpu_trace_ring(
      ID3D11Device *dev,
      ID3D11DeviceContext *ctx,
      ID3D11ShaderResourceView *srv,
      ComPtr<ID3D11Buffer> &stage_cache,
      std::vector<std::uint32_t> &words
    ) {
      using namespace models::host_sbs_gpu_trace;
      if (!srv) {
        return false;
      }
      auto buffer = readback::source_of<ID3D11Buffer>(srv);
      if (!buffer) {
        return false;
      }
      D3D11_BUFFER_DESC desc {};
      buffer->GetDesc(&desc);
      if (
        desc.ByteWidth != ring_byte_count ||
        desc.StructureByteStride != sizeof(std::uint32_t)
      ) {
        return false;
      }
      if (!readback::queue_copy(dev, ctx, buffer.Get(), desc, stage_cache)) {
        return false;
      }
      readback::mapped_read_t mapped {ctx, stage_cache.Get()};
      if (!mapped) {
        return false;
      }
      words.resize(ring_word_count);
      std::memcpy(words.data(), mapped.pData, ring_byte_count);
      mapped.unmap();
      return
        words[word_index(header_word_e::schema)] == ring_schema &&
        words[word_index(header_word_e::tag)] == ring_tag &&
        words[word_index(header_word_e::capacity)] == capacity &&
        words[word_index(header_word_e::record_words)] == record_word_count;
    }

    struct gpu_trace_replay_summary_t {
      std::uint32_t committed_count = 0u;
      std::uint64_t next_sequence = 0u;
      std::size_t force_submissions = 0u;
      std::size_t gpu_undecided_submissions = 0u;
      std::size_t depth_infer = 0u;
      std::size_t depth_reuse = 0u;
      std::size_t subtitle_suppressed = 0u;
      std::size_t optional_text_mask = 0u;
      std::size_t subtitle_abstention = 0u;
      std::uint64_t newest_frame_id = 0u;
      std::uint64_t newest_analysis_generation = 0u;
      std::uint64_t newest_domain_tag = 0u;
      std::uint32_t newest_source_width = 0u;
      std::uint32_t newest_source_height = 0u;
      std::uint32_t newest_field_width = 0u;
      std::uint32_t newest_field_height = 0u;
      bool newest_input_domain_reset = false;
    };

    bool validate_complete_gpu_trace_replay(
      const std::vector<std::uint32_t> &words,
      const std::vector<std::uint64_t> &expected_observation_timestamps,
      const std::size_t expected_count,
      const std::size_t expected_force_submissions,
      const std::size_t expected_gpu_submissions,
      const std::uint64_t expected_newest_frame_id,
      const std::uint64_t expected_analysis_generation,
      const std::uint64_t expected_domain_tag,
      const std::uint32_t expected_source_width,
      const std::uint32_t expected_source_height,
      const std::uint32_t expected_field_width,
      const std::uint32_t expected_field_height,
      const bool expected_newest_input_domain_reset,
      gpu_trace_replay_summary_t &summary
    ) {
      using namespace models::host_sbs_gpu_trace;
      summary = {};
      if (words.size() != ring_word_count || expected_count == 0u ||
          expected_count > capacity || expected_newest_frame_id < expected_count ||
          expected_observation_timestamps.size() < expected_newest_frame_id) {
        return false;
      }
      const auto header = [&words](const header_word_e field) {
        return words[word_index(field)];
      };
      if (header(header_word_e::schema) != ring_schema ||
          header(header_word_e::tag) != ring_tag ||
          header(header_word_e::capacity) != capacity ||
          header(header_word_e::record_words) != record_word_count) {
        return false;
      }
      for (std::size_t index = word_index(header_word_e::reserved_begin);
           index < header_word_count; ++index) {
        if (words[index] != 0u) {
          return false;
        }
      }
      summary.next_sequence = join_u64(
        header(header_word_e::next_sequence_low),
        header(header_word_e::next_sequence_high)
      );
      const auto next_slot = header(header_word_e::next_slot);
      summary.committed_count = header(header_word_e::committed_count);
      if (next_slot >= capacity || summary.committed_count != expected_count ||
          summary.next_sequence <= summary.committed_count) {
        return false;
      }

      const auto oldest_sequence = summary.next_sequence - summary.committed_count;
      const auto oldest_slot =
        (next_slot + capacity - summary.committed_count) % capacity;
      const auto expected_oldest_frame =
        expected_newest_frame_id - summary.committed_count + 1u;
      for (std::uint32_t ordinal = 0u; ordinal < summary.committed_count; ++ordinal) {
        const auto slot = (oldest_slot + ordinal) % capacity;
        const auto base = record_base(slot);
        const auto record = [base, &words](const record_word_e field) {
          return words[base + word_index(field)];
        };
        const auto expected_frame_id = expected_oldest_frame + ordinal;
        const auto expected_observation_timestamp =
          expected_observation_timestamps[expected_frame_id - 1u];
        if (record(record_word_e::schema) != ring_schema ||
            record(record_word_e::commit_tag) != record_tag ||
            join_u64(
              record(record_word_e::sequence_low),
              record(record_word_e::sequence_high)
            ) != oldest_sequence + ordinal ||
            join_u64(record(record_word_e::frame_low), record(record_word_e::frame_high)) !=
              expected_frame_id ||
            expected_observation_timestamp == 0u ||
            join_u64(
              record(record_word_e::observation_timestamp_low),
              record(record_word_e::observation_timestamp_high)
            ) != expected_observation_timestamp ||
            record(record_word_e::transaction_words) != transaction_word_count ||
            record(record_word_e::reserved0) != 0u ||
            record(record_word_e::source_width) != expected_source_width ||
            record(record_word_e::source_height) != expected_source_height ||
            record(record_word_e::field_width) != expected_field_width ||
            record(record_word_e::field_height) != expected_field_height ||
            join_u64(
              record(record_word_e::analysis_generation_low),
              record(record_word_e::analysis_generation_high)
            ) != expected_analysis_generation ||
            join_u64(
              record(record_word_e::domain_tag_low),
              record(record_word_e::domain_tag_high)
            ) != expected_domain_tag) {
          return false;
        }
        for (std::size_t index = word_index(record_word_e::reserved_begin);
             index < record_word_count; ++index) {
          if (words[base + index] != 0u) {
            return false;
          }
        }

        const auto submission_class = static_cast<submission_class_e>(
          record(record_word_e::submission_class)
        );
        if (submission_class == submission_class_e::force_infer) {
          ++summary.force_submissions;
        } else if (submission_class == submission_class_e::gpu_undecided) {
          ++summary.gpu_undecided_submissions;
        } else {
          return false;
        }
        std::array<std::uint32_t, transaction_word_count> transaction {};
        for (std::size_t index = 0u; index < transaction.size(); ++index) {
          transaction[index] = words[
            base + word_index(record_word_e::transaction_begin) + index
          ];
        }
        const auto token = join_u64(
          record(record_word_e::transaction_token_low),
          record(record_word_e::transaction_token_high)
        );
        const auto receipt = authenticate_receipt(
          transaction,
          token,
          record(record_word_e::expected_work),
          submission_class
        );
        if (!receipt.receipt_valid ||
            record(record_word_e::depth_disposition) !=
              static_cast<std::uint32_t>(receipt.depth)) {
          return false;
        }
        if (receipt.depth == depth_disposition_e::infer) {
          ++summary.depth_infer;
        } else if (receipt.depth == depth_disposition_e::reuse) {
          ++summary.depth_reuse;
        } else {
          return false;
        }
        const auto flags = record(record_word_e::flags);
        const auto subtitle = classify_subtitle_disposition(
          record(record_word_e::expected_work),
          static_cast<host_subtitle_outcome_e>(
            record(record_word_e::host_subtitle_outcome)
          ),
          receipt,
          flags
        );
        if (subtitle == subtitle_disposition_e::invalid ||
            record(record_word_e::subtitle_disposition) !=
              static_cast<std::uint32_t>(subtitle)) {
          return false;
        }
        if (subtitle == subtitle_disposition_e::suppressed) {
          ++summary.subtitle_suppressed;
        } else if (subtitle == subtitle_disposition_e::optional_text_mask) {
          ++summary.optional_text_mask;
        } else if (subtitle == subtitle_disposition_e::abstention) {
          ++summary.subtitle_abstention;
        }

        if (ordinal + 1u == summary.committed_count) {
          summary.newest_frame_id = join_u64(
            record(record_word_e::frame_low), record(record_word_e::frame_high)
          );
          summary.newest_analysis_generation = join_u64(
            record(record_word_e::analysis_generation_low),
            record(record_word_e::analysis_generation_high)
          );
          summary.newest_domain_tag = join_u64(
            record(record_word_e::domain_tag_low),
            record(record_word_e::domain_tag_high)
          );
          summary.newest_source_width = record(record_word_e::source_width);
          summary.newest_source_height = record(record_word_e::source_height);
          summary.newest_field_width = record(record_word_e::field_width);
          summary.newest_field_height = record(record_word_e::field_height);
          summary.newest_input_domain_reset = (flags & input_domain_reset) != 0u;
        }
      }
      return summary.force_submissions == expected_force_submissions &&
             summary.gpu_undecided_submissions == expected_gpu_submissions &&
             summary.force_submissions + summary.gpu_undecided_submissions == expected_count &&
             summary.depth_infer + summary.depth_reuse == expected_count &&
             summary.subtitle_suppressed + summary.optional_text_mask +
                 summary.subtitle_abstention ==
               expected_count &&
             summary.newest_frame_id == expected_newest_frame_id &&
             summary.newest_analysis_generation == expected_analysis_generation &&
             summary.newest_domain_tag == expected_domain_tag &&
             summary.newest_source_width == expected_source_width &&
             summary.newest_source_height == expected_source_height &&
             summary.newest_field_width == expected_field_width &&
             summary.newest_field_height == expected_field_height &&
             summary.newest_input_domain_reset == expected_newest_input_domain_reset;
    }

    std::string frame_extension(const fs::path &path) {
      auto ext = path.extension().string();
      for (auto &ch : ext) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      }
      return ext;
    }

    // Keep output identities tied to source identities. Positional renumbering made a dropped
    // source frame silently shift every depth/SBS/source comparison by one.
    std::string source_frame_id(const fs::path &path) {
      std::string stem = path.stem().string();
      size_t split = stem.find_last_of('_');
      std::string id = split == std::string::npos ? "" : stem.substr(split + 1);
      if (!id.empty() && std::all_of(id.begin(), id.end(), [](unsigned char c) {
            return std::isdigit(c);
          })) {
        return id;
      }
      return {};
    }

    bool numeric_frame_less(const fs::path &left, const fs::path &right) {
      auto left_id = source_frame_id(left);
      auto right_id = source_frame_id(right);
      if (!left_id.empty() && !right_id.empty()) {
        auto trim_zeroes = [](const std::string &value) {
          const auto first = value.find_first_not_of('0');
          return first == std::string::npos ? std::string_view(value).substr(value.size() - 1) :
                                             std::string_view(value).substr(first);
        };
        const auto left_number = trim_zeroes(left_id);
        const auto right_number = trim_zeroes(right_id);
        if (left_number.size() != right_number.size()) {
          return left_number.size() < right_number.size();
        }
        if (left_number != right_number) {
          return left_number < right_number;
        }
      } else if (left_id.empty() != right_id.empty()) {
        return !left_id.empty();
      }
      return left.filename().string() < right.filename().string();
    }

    std::string frame_id(const fs::path &path, size_t fallback) {
      auto id = source_frame_id(path);
      if (!id.empty()) {
        return id;
      }
      char buf[16];
      snprintf(buf, sizeof(buf), "%05zu", fallback);
      return buf;
    }

    // ---- D3D helpers ----

    ComPtr<ID3DBlob> compile(const char *file, const char *entry, const char *model,
                            const D3D_SHADER_MACRO *macros = nullptr) {
      std::wstring wfile(file, file + strlen(file));
      ComPtr<ID3DBlob> blob, err;
      HRESULT hr = D3DCompileFromFile(wfile.c_str(), macros, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, model, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
      if (FAILED(hr)) {
        BOOST_LOG(error) << "sbs-bench: shader compile failed [" << file << "]: "
                         << (err ? (const char *) err->GetBufferPointer() : "?");
        return nullptr;
      }
      return blob;
    }

    // ---- argument parsing ----

    const char *artifact_mode_name(artifact_mode_e mode) {
      switch (mode) {
        case artifact_mode_e::evaluation:
          return "evaluation";
        case artifact_mode_e::adaptive:
          return "adaptive";
        case artifact_mode_e::conversion:
          return "conversion";
      }
      return "evaluation";
    }

    bool parse_opts_unchecked(int argc, char **argv, opts &o);

    bool parse_opts(int argc, char **argv, opts &o) {
      // std::stoi/stod/stoull throw on a missing or non-numeric value. Report that as an
      // ordinary argument error instead of terminating the process.
      try {
        return parse_opts_unchecked(argc, argv, o);
      } catch (const std::exception &exception) {
        BOOST_LOG(error) << "sbs-bench: invalid numeric argument value: " << exception.what();
        return false;
      }
    }

    bool parse_opts_unchecked(int argc, char **argv, opts &o) {
      for (int i = 0; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&](const char *n) -> std::string {
          if (i + 1 >= argc) {
            BOOST_LOG(error) << "sbs-bench: " << n << " needs a value";
            return "";
          }
          return argv[++i];
        };
        if (a == "--frames") {
          o.frames = next("--frames");
        } else if (a == "--observation-timeline") {
          o.observation_timeline = next("--observation-timeline");
        } else if (a == "--device-conditional-replay") {
          o.device_conditional_replay = true;
        } else if (a == "--device-conditional-replay-control") {
          o.device_conditional_replay_control = true;
        } else if (a == "--text-groups") {
          if (o.text_groups) return false;
          o.text_groups = true;
        } else if (a == "--text-mask-qualification") {
          if (o.text_mask_qualification) return false;
          o.text_mask_qualification = true;
        } else if (a == "--out") {
          o.out = next("--out");
        } else if (a == "--depth-front") {
          o.depth.front = std::stof(next("--depth-front"));
        } else if (a == "--depth-behind") {
          o.depth.behind = std::stof(next("--depth-behind"));
        } else if (a == "--max-width") {
          o.max_width = std::stoi(next("--max-width"));
        } else if (a == "--limit") {
          o.limit = std::stoi(next("--limit"));
        } else if (a == "--output-every") {
          o.output_every = std::max(1, std::stoi(next("--output-every")));
        } else {
          BOOST_LOG(error) << "sbs-bench: unknown arg '" << a << "'";
          return false;
        }
      }
      return validate_opts(o);
    }

  }  // namespace

  bool validate_opts(const opts &o) {
    // The depth follows the time between pictures, and texts are held and moved by it.
    if (o.frames.empty() || o.out.empty() || o.observation_timeline.empty()) {
      BOOST_LOG(error) << "sbs-bench: --frames DIR, --out DIR and --observation-timeline FILE are required";
      return false;
    }
    if (!stereo_depth::valid(o.depth)) {
      BOOST_LOG(error) << "sbs-bench: --depth-front and --depth-behind are percent of the picture's width: "
                       << "behind 0 to " << stereo_depth::behind_maximum << ", both together 0 to " << stereo_depth::total_maximum;
      return false;
    }
    const bool conditional_replay = o.device_conditional_replay || o.device_conditional_replay_control;
    if (o.text_groups && !o.text_mask_qualification) {
      BOOST_LOG(error) << "sbs-bench: --text-groups requires --text-mask-qualification";
      return false;
    }
    if (o.text_mask_qualification && (o.follow || conditional_replay || o.artifacts != artifact_mode_e::evaluation || o.output_every != 1)) {
      BOOST_LOG(error) << "sbs-bench: --text-mask-qualification requires ordinary SDR evaluation, "
                          "--output-every 1 and no device-conditional replay";
      return false;
    }
    if (o.device_conditional_replay && o.device_conditional_replay_control) {
      BOOST_LOG(error)
        << "sbs-bench: --device-conditional-replay and "
           "--device-conditional-replay-control are mutually exclusive";
      return false;
    }
    if (conditional_replay &&
        (o.artifacts != artifact_mode_e::evaluation || o.follow || o.output_every != 1)) {
      BOOST_LOG(error)
        << "sbs-bench: device-conditional replay evidence requires evaluation artifacts, "
           "output cadence 1, and forbids follow";
      return false;
    }
    if (o.follow != (o.artifacts != artifact_mode_e::evaluation)) {
      BOOST_LOG(error) << "sbs-bench: whole-clip artifacts require the raw memory transport";
      return false;
    }
    if (o.follow &&
        ((o.follow_format != "bgra8" && o.follow_format != "gbrpf32le") ||
         o.follow_count == 0u || o.limit != 0 || o.output_every != 1)) {
      BOOST_LOG(error) << "sbs-bench: invalid raw transport whole-clip settings";
      return false;
    }
    if (o.transient_raster_hard_cap_bytes != 0 &&
        (!o.follow || o.artifacts != artifact_mode_e::conversion)) {
      BOOST_LOG(error) << "sbs-bench: the transient-raster hard cap requires raw transport conversion";
      return false;
    }
    if (o.artifacts == artifact_mode_e::conversion && o.output_every != 1) {
      BOOST_LOG(error) << "sbs-bench: conversion artifacts require --output-every 1";
      return false;
    }
    return true;
  }

  bool detail::validate_text_mask_sources(const std::vector<fs::path> &frames, std::string &error) {
    error.clear();
    if (frames.empty() || frames.size() > 64u) {
      error = "text mask qualification requires 1..64 immutable SDR PNG sources";
      return false;
    }
    // Evidence paths use the numeric filename suffix or the zero-based position.
    // Check both in one namespace before a later frame can overwrite an earlier one.
    std::set<std::string> ids;
    for (std::size_t fi = 0; fi < frames.size(); ++fi) {
      if (frame_extension(frames[fi]) != ".png") {
        error = "text mask qualification requires PNG sources: " + frames[fi].filename().string();
        return false;
      }
      const auto id = frame_id(frames[fi], fi);
      if (!ids.insert(id).second) {
        error = "duplicate text mask qualification frame ID: " + id;
        return false;
      }
    }
    return true;
  }

  int run_core(
    opts o,
    offline_sbs::raw_frame_transport *transport,
    native_pass_output_t *native_output = nullptr
  ) {
    // Only the native pass follows a producer, and always through its raw memory transport.
    if ((transport != nullptr) != o.follow || (transport != nullptr) != (native_output != nullptr)) {
      BOOST_LOG(error) << "sbs-bench: raw transport requires bounded causal whole-clip input";
      return 2;
    }
    if (!transport && !wic_init()) {
      BOOST_LOG(error) << "sbs-bench: WIC init failed";
      return 3;
    }

    // A directory clip is SDR PNG or JPEG frames read through WIC. The raw transport carries
    // SDR BGRA8 or linear-scRGB planar float frames.
    std::vector<fs::path> frames;
    std::string sdr_raster_format;
    std::error_code ec;
    if (!fs::is_directory(o.frames, ec) || ec) {
      BOOST_LOG(error) << "sbs-bench: --frames is not a readable directory: " << o.frames;
      return 4;
    }
    if (!o.follow) {
      for (auto &e : fs::directory_iterator(o.frames, ec)) {
        if (!e.is_regular_file()) {
          continue;
        }
        const auto ext = frame_extension(e.path());
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg") {
          sdr_raster_format = ext == ".png" ? "png" : "jpeg";
          frames.push_back(e.path());
        }
      }
    }
    const bool hdr_source = o.follow_format == "gbrpf32le";
    if (!o.follow) {
      std::sort(frames.begin(), frames.end(), numeric_frame_less);
      if (o.limit > 0 && (int) frames.size() > o.limit) {
        frames.resize(o.limit);
      }
    }
    if (
      o.device_conditional_replay &&
      frames.size() > models::host_sbs_gpu_trace::capacity
    ) {
      BOOST_LOG(error)
        << "sbs-bench: --device-conditional-replay is limited to the complete "
        << models::host_sbs_gpu_trace::capacity
        << "-record diagnostic ring; select a shorter clip or use --limit";
      return 4;
    }
    if (!o.follow && frames.empty()) {
      BOOST_LOG(error) << "sbs-bench: no supported png/jpg frames in " << o.frames;
      return 4;
    }
    if (o.text_mask_qualification) {
      std::string source_error;
      if (!detail::validate_text_mask_sources(frames, source_error)) {
        BOOST_LOG(error) << "sbs-bench: " << source_error;
        return 4;
      }
      sdr_raster_format = "png";
    }
    std::vector<std::uint64_t> observation_timestamps;
    std::string timeline_error;
    if (!models::host_sbs_observation_timeline::read(
          o.observation_timeline,
          observation_timestamps,
          timeline_error
        )) {
      BOOST_LOG(error) << "sbs-bench: invalid --observation-timeline: " << timeline_error;
      return 4;
    }
    const auto expected_timeline_count = o.follow ? o.follow_count : frames.size();
    if (expected_timeline_count == 0u ||
        observation_timestamps.size() != expected_timeline_count) {
      BOOST_LOG(error)
        << "sbs-bench: observation timeline count " << observation_timestamps.size()
        << " does not match the selected source frame count " << expected_timeline_count;
      return 4;
    }
    const std::string observation_timeline_sha256 = sha256_file_hex(o.observation_timeline);
    if (observation_timeline_sha256.empty()) {
      BOOST_LOG(error) << "sbs-bench: could not hash --observation-timeline";
      return 4;
    }
    fs::create_directories(o.out, ec);
    if (ec) {
      BOOST_LOG(error) << "sbs-bench: cannot create output directory " << o.out;
      return 4;
    }
    if (o.text_mask_qualification) {
      const auto directory = fs::path(o.out) / "text-mask";
      if (fs::exists(directory, ec) || ec || !fs::create_directory(directory, ec) || ec) {
        BOOST_LOG(error) << "sbs-bench: text mask qualification requires a fresh sidecar directory";
        return 4;
      }
    }

    // Inherit the loaded config, then pin one depth update per source frame. The benchmark is
    // frame-driven rather than wall-clock-driven, so cadence throttling would make the result
    // depend on machine speed. A conversion has no control of its own: its depth is the default.
    auto sbs_cfg = config::video.sbs;
    sbs_cfg.depth = o.depth;
    if (!transport) {
      // Benchmark processes always measure. A Web UI conversion (raw transport) keeps the
      // user's own diagnostics setting: nobody reads its timings otherwise.
      config::sunshine.diagnostics_enabled = true;
      sbs_perf::set_enabled(true);
      sbs_perf::reset();
    }
    const auto model = video::host_sbs_v2_depth_model();
    // The fused model has one public high-resolution input/output pair. Capture the exact input
    // snapshot for ordinary production evaluation; raw_<frame-id>.f32 already publishes the same
    // high-resolution refined output, so diagnostics must not create a second output artifact or
    // GPU resource. Adaptive branch replay does not publish this model-boundary evidence.
    const bool capture_convex2x_diagnostics =
      o.artifacts == artifact_mode_e::evaluation &&
      !o.device_conditional_replay && !o.device_conditional_replay_control &&
      o.output_every == 1;
    const bool whole_clip_mode = o.artifacts != artifact_mode_e::evaluation;
    const bool device_conditional_replay_evidence =
      o.device_conditional_replay || o.device_conditional_replay_control;
    const std::string discovered_input_frame_format =
      transport ? (hdr_source ? "linear-scRGB-f32-planar" : "sRGB-BGRA8-raw") :
      (sdr_raster_format == "jpeg" ? "sRGB-JPEG-WIC" : "sRGB-PNG-WIC");
    // The depth field remembers the picture before, so depth cadence is always one inference per
    // source frame.
    constexpr int effective_depth_every = 1;
    const int max_width =
      o.max_width > 0 ? o.max_width : config::video.sbs.max_encode_width;
    constexpr std::size_t follow_first_sequence = 1u;
    std::size_t adaptive_state_frame_count = 0;
    if (whole_clip_mode) {
      offline_sbs::completion_header_t header;
      header.adaptive_schema = sbs_adaptive_state::schema_version;
      header.adaptive_contract_sha256 = sbs_adaptive_state::contract_canonical_sha256;
      header.source = sbs_adaptive_state::source;
      header.capture = sbs_adaptive_state::capture;
      for (std::size_t index = 0; index < sbs_adaptive_state::fields.size(); ++index) {
        header.fields[index].name = sbs_adaptive_state::fields[index].name;
        header.fields[index].type = sbs_adaptive_state::fields[index].json_type;
      }
      header.model = model.name;
      header.depth_front = sbs_cfg.depth.front;
      header.depth_behind = sbs_cfg.depth.behind;
      header.depth_reuse_interval = effective_depth_every;
      header.source_format = o.follow_format == "bgra8" ?
                               offline_sbs::raw_pixel_format::bgra8 :
                               offline_sbs::raw_pixel_format::gbrpf32le;
      header.source_frame_count = o.follow_count;
      header.first_sequence = follow_first_sequence;
      header.sbs_enabled = o.artifacts == artifact_mode_e::conversion;
      transport->completion.publish_header(std::move(header));
    }

    BOOST_LOG(info) << "sbs-bench: "
                    << (o.follow ? "following producer frames" :
                                   std::to_string(frames.size()) + " frames")
                    << ", model '" << model.name
                    << "', in front " << sbs_cfg.depth.front << " %, behind " << sbs_cfg.depth.behind << " %"
                    << " -> " << o.out;

    // ---- D3D device + shaders ----
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl;
    const D3D_FEATURE_LEVEL want_fl[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, want_fl, 2, D3D11_SDK_VERSION, &dev, &fl, &ctx))) {
      BOOST_LOG(error) << "sbs-bench: D3D11CreateDevice failed";
      return 5;
    }

    // GPU timing is an evaluation diagnostic. Normal conversion must not Flush and wait on a
    // timestamp fence every frame; its staging/encoder pipeline owns the required synchronization.
    ComPtr<ID3D11Query> warp_disjoint, warp_start, warp_end;
    if (o.artifacts == artifact_mode_e::evaluation) {
      D3D11_QUERY_DESC qd = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
      if (FAILED(dev->CreateQuery(&qd, &warp_disjoint))) {
        warp_disjoint.Reset();
      }
      qd.Query = D3D11_QUERY_TIMESTAMP;
      if (FAILED(dev->CreateQuery(&qd, &warp_start))) {
        warp_start.Reset();
      }
      if (FAILED(dev->CreateQuery(&qd, &warp_end))) {
        warp_end.Reset();
      }
    }

    // The picture is drawn by the production V2 renderer itself. Diagnostic entry points remain in
    // their dump-only shader so they cannot grow the live shader root.
    constexpr auto diagnostic_shader = SUNSHINE_SHADERS_DIR "/sbs_reprojection_v2_diagnostics_ps.hlsl";
    host_pass::pass_t production_pass;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps, mask_ps, mapping_ps;
    scene_taps_t scene_taps;
    if (o.artifacts != artifact_mode_e::adaptive) {
      const auto renderer = host_pass::load_renderer(fs::path {SUNSHINE_SHADERS_DIR});
      if (!renderer.authenticated) {
        BOOST_LOG(error)
          << "sbs-bench: production V2 renderer source closure is unauthenticated";
        return 6;
      }
      const auto &vs_bytecode = renderer.vertex;
      const auto &ps_bytecode = renderer.pixel;
      if (!vs_bytecode || !ps_bytecode || !production_pass.initialize_soft_edges(dev.Get(), renderer.soft_edges) ||
          FAILED(dev->CreateVertexShader(
            vs_bytecode->data(), vs_bytecode->size(), nullptr, &vs)) ||
          FAILED(dev->CreatePixelShader(
            ps_bytecode->data(), ps_bytecode->size(), nullptr, &ps))) {
        BOOST_LOG(error) << "sbs-bench: authenticated V2 renderer creation failed";
        return 6;
      }
    }
    if (o.artifacts == artifact_mode_e::evaluation) {
      auto mask_ps_blob = compile(diagnostic_shader, "mask_ps", "ps_5_0");
      auto mapping_ps_blob = compile(diagnostic_shader, "mapping_ps", "ps_5_0");
      constexpr auto &entries = scene_taps_t::entries;
      for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto code = compile(diagnostic_shader, entries[i], "ps_5_0");
        if (!code || FAILED(dev->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
                                                   nullptr, &scene_taps.programs[i]))) {
          BOOST_LOG(error) << "sbs-bench: diagnostic sample shader creation failed for " << entries[i];
          return 6;
        }
      }
      if (!mask_ps_blob || !mapping_ps_blob ||
          FAILED(dev->CreatePixelShader(
            mask_ps_blob->GetBufferPointer(), mask_ps_blob->GetBufferSize(), nullptr, &mask_ps)) ||
          FAILED(dev->CreatePixelShader(
            mapping_ps_blob->GetBufferPointer(), mapping_ps_blob->GetBufferSize(), nullptr,
            &mapping_ps)) ||
          !mask_ps || !mapping_ps) {
        BOOST_LOG(error) << "sbs-bench: diagnostic shader creation failed";
        return 6;
      }
    }
    if (o.artifacts != artifact_mode_e::adaptive && (!vs || !ps)) {
      BOOST_LOG(error) << "sbs-bench: render shaders are unavailable";
      return 6;
    }

    ComPtr<ID3D11SamplerState> sampler;
    {
      const auto sd = host_pass::sampler_desc();
      dev->CreateSamplerState(&sd, &sampler);
    }

    // ---- estimator ----
    const bool conversion_subtitle_model = transport && o.artifacts == artifact_mode_e::conversion;
    const auto estimator = std::make_unique<models::video_depth_estimator>(
      dev,
      ctx,
      fs::path(SUNSHINE_ASSETS_DIR),
      sbs_cfg,
      model
    );
    if (estimator->has_terminal_failure()) {
      BOOST_LOG(error)
        << "sbs-bench: the production V2 estimator failed to initialize; refusing to "
           "emit output without authenticated depth-health and resolved-shape evidence";
      return 5;
    }
    bool subtitle_draw_ready = false;
    bool follow_subtitle_fallback_logged = false;
    if (o.follow || o.text_mask_qualification) {
      // Follow conversion and qualification both take the live route.
      auto programs = host_pass::prepare_subtitle_programs(*estimator, dev.Get(), {fs::path(SUNSHINE_SHADERS_DIR).string(), o.text_mask_qualification});
      const auto setup_error = programs.error;
      production_pass.adopt(std::move(programs));
      subtitle_draw_ready = production_pass.subtitles_ready();
      if (subtitle_draw_ready && conversion_subtitle_model) {
        BOOST_LOG(info) << "Offline conversion uses the text mask model";
      }
      if (!subtitle_draw_ready) {
        if (o.text_mask_qualification) {
          BOOST_LOG(error) << "sbs-bench: text mask qualification setup failed: " << setup_error;
          return 5;
        }
        BOOST_LOG(warning) << "sbs-bench: letters unavailable, the scene is drawn without them: " << setup_error;
        follow_subtitle_fallback_logged = true;
      }
    }

    // Per-run state built lazily on the first frame (once we know the input size).
    ComPtr<ID3D11Texture2D> sbs_tex, sbs_stage;
    ComPtr<ID3D11RenderTargetView> sbs_rtv;
    ComPtr<ID3D11ShaderResourceView> sbs_srv;
    ComPtr<ID3D11Texture2D> qualified_sbs_tex, qualified_sbs_stage, qualified_mask_stage;
    ComPtr<ID3D11RenderTargetView> qualified_sbs_rtv;
    std::array<ComPtr<ID3D11Texture2D>, 3> letter_stages;
    ComPtr<ID3D11Buffer> letter_shift_stage, evidence_buffer_stage;
    nlohmann::json qualified_text_mask_frames = nlohmann::json::array();
    auto &text_groups = production_pass.groups();
    nlohmann::json grouped_frames = nlohmann::json::array();
    ComPtr<ID3D11Texture2D> group_stage;
    ComPtr<ID3D11Texture2D> warp_mask_tex, warp_mask_stage;
    ComPtr<ID3D11RenderTargetView> warp_mask_rtv;
    ComPtr<ID3D11Texture2D> warp_mapping_tex, warp_mapping_stage;
    ComPtr<ID3D11RenderTargetView> warp_mapping_rtv;
    D3D11_VIEWPORT vp = {};
    UINT sbs_w = 0, sbs_h = 0;
    ComPtr<ID3D11Buffer> raw_depth_stage;
    ComPtr<ID3D11Buffer> convex2x_model_input_stage;
    // What every evaluated picture was drawn with: Base and the two fields that travel with it.
    struct drawn_field_t {
      const char *name;
      const char *meaning;
      std::array<UINT, 2> size {};
      ComPtr<ID3D11Texture2D> stage;
    };
    std::array<drawn_field_t, 3> drawn_fields {{
      {"base_parallax", "the scene's shift for one eye in shares of the width, positive in front of the screen"},
      {"eye_shifts", "left eye above right eye: a place x of the source is seen at x + shift by the left eye and at x - shift by the right one, in shares of the width"},
      {"shown_rows", "on every fourth cell of the content: the source row shown minus the output row in shares of the height, the same for both eyes"},
    }};
    ComPtr<ID3D11Buffer> depth_state_stage;
    ComPtr<ID3D11Buffer> depth_health_state_stage;
    // Evaluation authenticates the tagged depth-health state of every source observation.
    // Whole-clip follow/conversion already emits the adaptive-state transport instead.
    std::size_t health_state_observations = 0u;
    bool raw_shape_written = false;
    std::shared_ptr<const models::composite_depth_runtime_provenance_t>
      convex2x_runtime_provenance;
    int convex2x_high_width = 0;
    int convex2x_high_height = 0;
    std::size_t convex2x_diagnostic_frame_count = 0u;
    std::string convex2x_diagnostics_sha256;
    bool warp_mapping_shape_written = false;

    int written = 0;
    models::depth_observation_views_t est;
    models::depth_completion_events_t completion;
    models::depth_call_status_t call_status;
    bool cuda_graph_captured = false;
    std::size_t tensorrt_enqueue_count = 0;
    std::optional<models::host_sbs_gpu_completion_receipt::receipt_t> device_conditional_publication;
    std::size_t device_conditional_force_submissions = 0u;
    std::size_t device_conditional_gpu_submissions = 0u;
    models::publication_receipt_poll_result publication_transport;
    std::size_t publication_receipt_infer = 0u;
    std::size_t publication_receipt_reuse = 0u;
    std::size_t publication_receipt_geometry_valid = 0u;
    std::size_t publication_receipt_owner_valid = 0u;
    std::size_t publication_receipt_current = 0u;
    std::size_t publication_receipt_stale = 0u;
    std::size_t publication_receipt_failures = 0u;
    const auto observe_publications = [&]() {
      publication_transport = estimator->poll_publication_receipts();
      publication_receipt_failures += publication_transport.failed ? 1u : 0u;
      device_conditional_publication = publication_transport.current_publication;
      for (std::size_t index = 0u; index < publication_transport.count; ++index) {
        const auto &receipt = publication_transport.receipts[index];
        using depth_e = models::host_sbs_gpu_completion_receipt::depth_disposition_e;
        publication_receipt_infer += receipt.depth == depth_e::infer ? 1u : 0u;
        publication_receipt_reuse += receipt.depth == depth_e::reuse ? 1u : 0u;
        publication_receipt_geometry_valid += receipt.geometry_valid ? 1u : 0u;
        publication_receipt_owner_valid += receipt.depth_owner_valid ? 1u : 0u;
        if (estimator->publication_is_current(receipt.expected)) {
          ++publication_receipt_current;
        } else {
          ++publication_receipt_stale;
        }
      }
    };
    ComPtr<ID3D11Buffer> device_conditional_trace_stage;
    std::vector<std::uint32_t> device_conditional_trace_words;
    UINT source_width = 0;
    UINT source_height = 0;
    std::optional<detail::resolved_sbs_geometry> resolved_output_geometry;
    bool conversion_raster_budget_admitted = false;
    std::size_t processed_frame_count = 0;
    // Declared before the post-render owner: its destructor joins before these counts are read.
    auto native_counts_guard = util::fail_guard([&]() {
      if (native_output) {
        native_output->source = processed_frame_count;
        native_output->adaptive = adaptive_state_frame_count;
        native_output->sbs = static_cast<std::uint64_t>(written);
      }
    });
    // Convert Video hands each packed frame and its evidence to the worker on one ordered
    // thread, so the next frame's inference overlaps the previous frame's encoder handoff.
    const bool asynchronous_follow_conversion =
      transport && o.artifacts == artifact_mode_e::conversion;
    std::unique_ptr<ordered_single_slot_pipeline_t<post_render_frame_t>>
      post_render_pipeline;
    if (asynchronous_follow_conversion) {
      try {
        post_render_pipeline = std::make_unique<
          ordered_single_slot_pipeline_t<post_render_frame_t>
        >([&](post_render_frame_t &&frame, const std::atomic_bool &stopping) {
          if (frame.processed_count > 1) {
            transport->source.wait_acknowledged(frame.processed_count - 1);
          }
          if (stopping.load(std::memory_order_acquire)) {
            throw std::runtime_error("post-render pipeline was stopped");
          }
          const auto format = frame.hdr ? offline_sbs::raw_pixel_format::rgba16f :
                                          offline_sbs::raw_pixel_format::bgra8;
          offline_sbs::raw_frame raw;
          raw.header = frame.raw_header;
          raw.header.width = frame.width;
          raw.header.height = frame.height;
          raw.header.format = format;
          raw.bgra = std::move(frame.bgra);
          raw.rgba16 = std::move(frame.rgba16);
          transport->sbs.publish(std::move(raw));
          if (stopping.load(std::memory_order_acquire)) {
            throw std::runtime_error("post-render pipeline was stopped");
          }

          offline_sbs::completion_frame_t completed;
          completed.source = frame.raw_header;
          completed.adaptive_state = frame.adaptive_state;
          completed.depth_updated = true;
          completed.sbs = offline_sbs::completion_sbs_info_t {frame.width, frame.height, format};
          transport->completion.publish_frame(std::move(completed));
          ++adaptive_state_frame_count;
        });
      } catch (const std::exception &exception) {
        BOOST_LOG(error) << "sbs-bench: cannot start bounded post-render pipeline: "
                         << exception.what();
        return 10;
      }
    }
    // Whole-clip input geometry and color format are immutable. Keep one upload texture/SRV for
    // the ordered pass instead of making the D3D runtime allocate and retire both objects for
    // every frame. The next upload occurs only after this frame's inference, draw, and readback
    // have completed, so a single resource has no cross-frame consumer hazard.
    ComPtr<ID3D11Texture2D> in_tex;
    ComPtr<ID3D11ShaderResourceView> in_srv;
    for (size_t fi = 0;; fi++) {
      const std::size_t global_sequence = fi + 1u;
      fs::path current_frame;
      std::optional<offline_sbs::raw_frame> raw_source;
      if (transport) {
        if (fi == o.follow_count) {
          // Terminal progress must not replace the final running ACK/state
          // before the worker has consumed that exact frame's evidence.
          transport->source.wait_acknowledged(fi);
          break;
        }
        // Adaptive snapshots and ACKs must stay coupled even when no SBS is emitted.
        if (global_sequence > 1 && !asynchronous_follow_conversion)
          transport->source.wait_acknowledged(global_sequence - 1);
        raw_source = transport->source.receive(global_sequence);
        current_frame = fs::path(o.frames) / follow_frame_filename(global_sequence, o.follow_format);
      } else if (fi >= frames.size()) {
        break;
      } else {
        current_frame = frames[fi];
      }

      rgba_image img;
      scrgb_image hdr_img;
      std::string exact_source_sha256;
      std::uint64_t source_raster_bytes = 0;
      bool loaded = false;
      if (transport) {
        const auto &header = raw_source->header;
        source_raster_bytes = raw_source->bytes();
        if (offline_sbs::raw_source_byte_bound(source_raster_bytes, hdr_source) > transport->byte_limit)
          throw std::runtime_error("raw source plus HDR upload exceeds the transient raster hard cap");
        if (hdr_source) {
          if (header.format != offline_sbs::raw_pixel_format::gbrpf32le)
            throw std::runtime_error("raw HDR source format changed");
          hdr_img.w = header.width;
          hdr_img.h = header.height;
          const auto pixels = std::size_t(header.width) * header.height;
          hdr_img.rgba16.resize(pixels * 4);
          for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
            for (unsigned channel = 0; channel < 3; ++channel) {
              const auto plane = channel == 0 ? 2u : channel == 1 ? 0u : 1u;
              const float value = raw_source->gbr32[plane * pixels + pixel];
              if (!std::isfinite(value) || std::abs(value) > 65504.0f)
                throw std::runtime_error("non-finite/out-of-range raw HDR source");
              hdr_img.rgba16[pixel * 4 + channel] = float_to_half(value);
            }
            hdr_img.rgba16[pixel * 4 + 3] = float_to_half(1.0f);
          }
          raw_source->gbr32.clear();
          raw_source->gbr32.shrink_to_fit();
        } else {
          if (header.format != offline_sbs::raw_pixel_format::bgra8)
            throw std::runtime_error("raw SDR source format changed");
          img.w = header.width;
          img.h = header.height;
          img.bgra = std::move(raw_source->bgra);
        }
        loaded = true;
      } else if (o.text_mask_qualification) {
        // The qualification hashes the exact byte snapshot it decodes, so its record and the
        // uploaded SRV cannot diverge.
        std::string exact_source_snapshot;
        loaded = read_file_snapshot(current_frame, exact_source_snapshot);
        source_raster_bytes = static_cast<std::uint64_t>(
          exact_source_snapshot.size()
        );
        if (loaded) {
          loaded = load_png(std::string_view(exact_source_snapshot), img);
        }
        if (loaded) {
          exact_source_sha256 = sha256_hex(exact_source_snapshot);
        }
      } else {
        loaded = load_png(current_frame, img);
      }
      if (!loaded) {
        if (o.text_mask_qualification) {
          BOOST_LOG(error) << "sbs-bench: text mask qualification requires a decodable PNG snapshot: " << current_frame;
          return 4;
        }
        if (whole_clip_mode) {
          BOOST_LOG(error) << "sbs-bench: invalid source frame " << current_frame;
          return 9;
        }
        BOOST_LOG(warning) << "sbs-bench: skip " << current_frame;
        continue;
      }
      const UINT frame_width = hdr_source ? hdr_img.w : img.w;
      const UINT frame_height = hdr_source ? hdr_img.h : img.h;
      if (!frame_width || !frame_height ||
          frame_width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
          frame_height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
        BOOST_LOG(error) << "sbs-bench: unsupported source dimensions in " << current_frame
                         << ": " << frame_width << "x" << frame_height;
        return 9;
      }
      if (source_width == 0) {
        // Preflight the full clip before uploading its first image.
        const auto rejection = models::host_sbs_v2_source_resolution_rejection_reason(frame_width, frame_height);
        if (!rejection.empty()) {
          BOOST_LOG(error) << "sbs-bench: unsupported estimator source " << frame_width << 'x'
                           << frame_height << ": " << rejection;
          return 9;
        }
        source_width = frame_width;
        source_height = frame_height;
      } else if (frame_width != source_width || frame_height != source_height) {
        BOOST_LOG(error) << "sbs-bench: mixed source dimensions are not a valid clip: first frame "
                         << source_width << "x" << source_height << ", " << current_frame
                         << " is " << frame_width << "x" << frame_height;
        return 9;
      }
      if (!resolved_output_geometry) {
        std::string geometry_error;
        resolved_output_geometry = detail::resolve_sbs_geometry(
          source_width,
          source_height,
          max_width,
          geometry_error
        );
        if (!resolved_output_geometry) {
          BOOST_LOG(error) << "sbs-bench: invalid resolved output geometry: "
                           << geometry_error;
          return 2;
        }
      }
      if (
        o.transient_raster_hard_cap_bytes != 0 &&
        !conversion_raster_budget_admitted
      ) {
        const auto &geometry = *resolved_output_geometry;
        std::uint64_t required_bytes = 0;
        try {
          required_bytes = offline_sbs::raw_raster_byte_bound(
            source_raster_bytes, geometry.sbs_width, geometry.sbs_height, hdr_source, false
          );
        } catch (const std::exception &exception) {
          BOOST_LOG(error)
            << "sbs-bench: cannot establish the single-slot transient-raster bound: "
            << exception.what();
          return 9;
        }
        if (required_bytes > o.transient_raster_hard_cap_bytes) {
          BOOST_LOG(error)
            << "sbs-bench: single-source/single-SBS conversion requires "
            << required_bytes << " transient raster bytes, exceeding the "
            << o.transient_raster_hard_cap_bytes
            << "-byte hard cap before the first SBS output snapshot";
          return 9;
        }
        conversion_raster_budget_admitted = true;
      }
      const std::string output_id = frame_id(current_frame, fi);

      // Input texture + SRV.
      const void *input_pixels = hdr_source ?
                                   static_cast<const void *>(hdr_img.rgba16.data()) :
                                   static_cast<const void *>(img.bgra.data());
      const UINT input_pitch = frame_width * (hdr_source ? 8u : 4u);
      const auto input_format = hdr_source ?
                                  DXGI_FORMAT_R16G16B16A16_FLOAT :
                                  DXGI_FORMAT_B8G8R8A8_UNORM;
      if (!in_tex) {
        D3D11_TEXTURE2D_DESC id = {};
        id.Width = frame_width;
        id.Height = frame_height;
        id.MipLevels = 1;
        id.ArraySize = 1;
        id.Format = input_format;
        id.SampleDesc.Count = 1;
        id.Usage = D3D11_USAGE_DEFAULT;
        id.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&id, nullptr, &in_tex))) {
          BOOST_LOG(error) << "sbs-bench: input texture creation failed";
          return 6;
        }
        if (FAILED(dev->CreateShaderResourceView(in_tex.Get(), nullptr, &in_srv))) {
          BOOST_LOG(error) << "sbs-bench: input SRV creation failed";
          return 6;
        }
      }
      ctx->UpdateSubresource(in_tex.Get(), 0, nullptr, input_pixels, input_pitch, 0);

      // First frame: size the SBS target. Per eye = the input resolution (so the clip size, not a
      // fixed constant, drives eval cost). The width is still capped at max_encode_width like the
      // live path.
      if (o.artifacts != artifact_mode_e::adaptive && !sbs_tex) {
        const auto &geometry = *resolved_output_geometry;
        sbs_w = geometry.sbs_width;
        sbs_h = geometry.sbs_height;
        // The offline source is always full-frame, so ROI is disabled. Upload the exact shared 48-byte
        // production b2 ABI, including its dormant tensor-content register.
        const auto repro_geometry = host_pass::geometry_constants(
          geometry.content_scale_x,
          geometry.content_scale_y
        );
        if (!repro_geometry ||
            FAILED(production_pass.upload_geometry(dev.Get(), ctx.Get(), *repro_geometry))) {
          BOOST_LOG(error) << "sbs-bench: reprojection constant-buffer creation failed";
          return 6;
        }
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = sbs_w;
        td.Height = sbs_h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = hdr_source ?
                      DXGI_FORMAT_R16G16B16A16_FLOAT :
                      DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &sbs_tex)) ||
            FAILED(dev->CreateRenderTargetView(sbs_tex.Get(), nullptr, &sbs_rtv)) ||
            FAILED(dev->CreateShaderResourceView(sbs_tex.Get(), nullptr, &sbs_srv))) {
          BOOST_LOG(error) << "sbs-bench: packed SBS target creation failed";
          return 6;
        }
        if (o.artifacts == artifact_mode_e::evaluation) {
          D3D11_TEXTURE2D_DESC mask_desc = td;
          mask_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
          mask_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
          if (FAILED(dev->CreateTexture2D(&mask_desc, nullptr, &warp_mask_tex)) ||
              FAILED(dev->CreateRenderTargetView(warp_mask_tex.Get(), nullptr, &warp_mask_rtv))) {
            BOOST_LOG(error) << "sbs-bench: warp-mask texture creation failed";
            return 6;
          }
          D3D11_TEXTURE2D_DESC mapping_desc = td;
          mapping_desc.Format = DXGI_FORMAT_R32G32_FLOAT;
          mapping_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
          if (!scene_taps.resize(dev.Get(), mapping_desc) ||
              FAILED(dev->CreateTexture2D(&mapping_desc, nullptr, &warp_mapping_tex)) ||
              FAILED(dev->CreateRenderTargetView(warp_mapping_tex.Get(), nullptr,
                                                 &warp_mapping_rtv))) {
            BOOST_LOG(error) << "sbs-bench: warp-mapping texture creation failed";
            return 6;
          }
        }
        D3D11_TEXTURE2D_DESC sd2 = td;
        sd2.Usage = D3D11_USAGE_STAGING;
        sd2.BindFlags = 0;
        sd2.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&sd2, nullptr, &sbs_stage))) {
          BOOST_LOG(error) << "sbs-bench: packed SBS staging texture creation failed";
          return 6;
        }
        vp = {0, 0, (float) sbs_w, (float) sbs_h, 0, 1};
        if (o.artifacts == artifact_mode_e::evaluation) {
          // Two numbers per output pixel: the place of the source the scene is sampled at.
          const nlohmann::ordered_json mapping_shape {
            {"schema", 3u},
            {"width", sbs_w},
            {"height", sbs_h},
            {"eye_width", geometry.eye_width},
            {"eye_height", geometry.eye_height},
            {"source_width", frame_width},
            {"source_height", frame_height},
            {"content_scale_x", geometry.content_scale_x},
            {"content_scale_y", geometry.content_scale_y},
            {"format", "R32G32_FLOAT"},
            {"dtype", "float32-le"},
            {"layout", "row-major"},
            {"channels", 2u},
            {"channel_names", nlohmann::ordered_json::array({"source_x", "source_y"})},
            {"range", "0 to 1 over the source, outside of it beside the picture"},
            {"validity", {
              {"content", "derive from content_scale_x/content_scale_y and packed output coordinate; 0, 0 outside"},
              {"beside_the_picture", "warp_mask_<frame-id>.png red == 1, where source_x left [0,1]"},
            }},
            {"live_sample", scene_sample_policy},
          };
          if (!publish_json_atomically(fs::path(o.out) / "warp_map_shape.json", mapping_shape)) {
            BOOST_LOG(error) << "sbs-bench: cannot write warp_map_shape.json";
            return 6;
          }
          warp_mapping_shape_written = true;
        }
        BOOST_LOG(info) << "sbs-bench: input " << frame_width << "x" << frame_height << " -> SBS "
                        << sbs_w << "x" << sbs_h
                        << (hdr_source ? " (linear scRGB -> FP16)" : " (sRGB SDR)");
      }

      // Submit and consume exactly one inference for this source frame.
      const auto input_color = hdr_source ?
                                 models::input_color_space::scrgb_hdr :
                                 models::input_color_space::srgb;
      // Depth cadence is fixed at one inference per source frame, so every frame is a depth update.
      const bool depth_updated = true;
      adaptive_state_words_t words {};
      const bool defer_adaptive_state_readback = o.artifacts == artifact_mode_e::conversion;
      // The V2 authentication contract rejects frame id 0, so the estimator is always fed
      // the 1-based global sequence.
      // Consume the same exact, nonblocking publication receipt as the live converter before
      // admission. A pending/missing receipt uses force inference without an additional wait.
      observe_publications();
      const auto estimator_frame_id =
        static_cast<std::uint64_t>(global_sequence);
      const auto observation_timestamp_us = observation_timestamps.at(global_sequence - 1u);
      constexpr auto replay_optional_work = models::depth_optional_work_mode_e::ordinary;
      // An empty, non-ROI request is resolved by the estimator to the complete supplied
      // raster. State it explicitly here so this headless selected-file path can never inherit
      // a live window-region request from another caller.
      const models::depth_input_region_t offline_full_frame_request {};
      models::gpu_adaptive_reuse_request replay_request {
        .observation_timestamp_us = observation_timestamp_us,
      };
      if (o.device_conditional_replay) {
        const auto *receipt = device_conditional_publication ? &*device_conditional_publication : nullptr;
        replay_request = models::make_gpu_adaptive_request(
          estimator_frame_id, true, receipt,
          receipt && estimator->publication_is_current(receipt->expected) ?
            receipt->expected : models::host_sbs_gpu_completion_receipt::expected_t {},
          observation_timestamp_us
        );
      }
      const auto submitted = estimator->estimate_depth(
        in_srv.Get(),
        input_color,
        estimator_frame_id,
        false,
        offline_full_frame_request,
        replay_optional_work,
        replay_request
      );
      const bool submitted_force = submitted.submission.inference_enqueued;
      const bool submitted_gpu_undecided =
        submitted.submission.gpu_undecided_transaction_enqueued;
      const auto replay_submission_class =
        o.device_conditional_replay ?
          models::classify_gpu_adaptive_submission(
            estimator_frame_id,
            replay_request,
            submitted_force,
            submitted_gpu_undecided
          ) :
          (o.device_conditional_replay_control && submitted_force &&
           !submitted_gpu_undecided ?
             models::gpu_adaptive_submission_class_e::force_infer :
             models::gpu_adaptive_submission_class_e::invalid);
      if (o.device_conditional_replay &&
          replay_submission_class ==
            models::gpu_adaptive_submission_class_e::invalid) {
        BOOST_LOG(error)
          << "sbs-bench: device-conditional replay frame " << output_id
          << " violated the shared production adaptive transaction policy";
        return 6;
      }
      auto finished = estimator->finish_pending_depth_for_evaluation(
        input_color,
        capture_convex2x_diagnostics
      );
      est = std::move(finished.observation);
      completion = finished.completion;
      call_status = finished.status;
      if ((whole_clip_mode || o.device_conditional_replay) &&
          (!est.completed_frame_valid ||
           est.completed_frame_id != estimator_frame_id)) {
        BOOST_LOG(error) << "sbs-bench: scheduled depth update for source frame "
                         << output_id << " did not complete the expected current-frame oracle "
                         << "(valid=" << (est.completed_frame_valid ? "true" : "false")
                         << ", completed_frame_id=" << est.completed_frame_id
                         << ", expected=" << estimator_frame_id << ')';
        return 6;
      }
      // Never degrade to silently flat output: every frame must publish the complete
      // authenticated V2 geometry chain.
      if (estimator->has_terminal_failure() ||
          !models::parallax_v2_result_is_authenticated(est)) {
        BOOST_LOG(error)
          << "sbs-bench: frame " << output_id
          << " did not publish authenticated V2 geometry (terminal="
          << (estimator->has_terminal_failure() ? "true" : "false")
          << "); aborting the run";
        return 6;
      }
      if (capture_convex2x_diagnostics) {
        const bool have_composite_runtime =
          est.composite_depth_runtime_provenance != nullptr;
        const bool have_any_composite_tensor =
          est.guidance_model_input_snapshot || est.refined_model_depth_snapshot ||
          est.guidance_width != 0 || est.guidance_height != 0 ||
          est.refined_width != 0 || est.refined_height != 0;
        if (!have_composite_runtime && have_any_composite_tensor) {
          BOOST_LOG(error)
            << "sbs-bench: fused diagnostic tensors appeared without authenticated "
               "composite runtime provenance on frame "
            << output_id;
          return 6;
        }
        if (have_composite_runtime) {
          const bool dimensions_are_exact =
            est.raw_width > 0 && est.raw_height > 0 &&
            est.field_width == est.raw_width &&
            est.field_height == est.raw_height &&
            est.guidance_width == est.raw_width &&
            est.guidance_height == est.raw_height &&
            est.refined_width == est.raw_width &&
            est.refined_height == est.raw_height;
          const bool diagnostic_aliases_are_exact =
            est.model_input_snapshot && est.raw_model_depth_snapshot &&
            est.guidance_model_input_snapshot &&
            est.refined_model_depth_snapshot &&
            est.guidance_model_input_snapshot.Get() ==
              est.model_input_snapshot.Get() &&
            est.refined_model_depth_snapshot.Get() ==
              est.raw_model_depth_snapshot.Get();
          const auto &runtime = *est.composite_depth_runtime_provenance;
          const std::string expected_active_manifest =
            std::string {models::prod_zipdepth_convex2x::logical_model} +
            ".active-engine.json";
          const bool provenance_complete =
            est.raw_model_provenance &&
            runtime.model == models::prod_zipdepth_convex2x::logical_model &&
            runtime.onnx_sha256 ==
              models::prod_zipdepth_convex2x::fused_onnx_sha256 &&
            runtime.embedded_dav2_onnx_sha256 ==
              models::prod_zipdepth_convex2x::dav2_onnx_sha256 &&
            runtime.zipdepth_checkpoint_sha256 ==
              models::prod_zipdepth_convex2x::zipdepth_checkpoint_sha256 &&
            runtime.guidance_preprocess_source_closure_sha256 ==
              est.raw_model_provenance->preprocess_source_closure_sha256 &&
            runtime.engine_recipe ==
              models::prod_zipdepth_convex2x::engine_recipe &&
            runtime.active_engine_manifest == expected_active_manifest &&
            runtime.embedded_dav2_onnx_sha256 ==
              est.raw_model_provenance->onnx_sha256 &&
            !runtime.engine_artifact.empty();
          if (!dimensions_are_exact || !diagnostic_aliases_are_exact ||
              !provenance_complete) {
            BOOST_LOG(error)
              << "sbs-bench: fused frame " << output_id
              << " lacks its exact same-frame single-high input/output snapshot, "
                 "resource-alias identity, or runtime provenance";
            return 6;
          }
          if (!convex2x_runtime_provenance) {
            convex2x_runtime_provenance =
              est.composite_depth_runtime_provenance;
            convex2x_high_width = est.raw_width;
            convex2x_high_height = est.raw_height;
          } else {
            const auto &latched = *convex2x_runtime_provenance;
            const bool shape_unchanged =
              convex2x_high_width == est.raw_width &&
              convex2x_high_height == est.raw_height;
            if (latched != runtime || !shape_unchanged) {
              BOOST_LOG(error)
                << "sbs-bench: fused single-high shape/provenance changed within one run at frame "
                << output_id;
              return 6;
            }
          }

          const std::size_t model_input_elements =
            static_cast<std::size_t>(3u) *
            static_cast<std::size_t>(est.raw_width) *
            static_cast<std::size_t>(est.raw_height);
          const fs::path model_input_path =
            fs::path(o.out) / ("model_input_" + output_id + ".f32");
          if (!dump_float_buffer(
                dev.Get(),
                ctx.Get(),
                est.model_input_snapshot.Get(),
                model_input_elements,
                model_input_path,
                convex2x_model_input_stage
              )) {
            BOOST_LOG(error)
              << "sbs-bench: cannot write fused single-high model input for frame "
              << output_id;
            return 6;
          }
          ++convex2x_diagnostic_frame_count;
        }
      }
      if (o.device_conditional_replay) {
        switch (replay_submission_class) {
          case models::gpu_adaptive_submission_class_e::gpu_undecided:
            ++device_conditional_gpu_submissions;
            break;
          case models::gpu_adaptive_submission_class_e::force_infer:
            ++device_conditional_force_submissions;
            break;
          case models::gpu_adaptive_submission_class_e::invalid:
            return 6;
        }
      }
      if (
        !est.input_region.valid() || est.input_region.is_video_region() ||
        est.input_region.authority !=
          models::depth_analysis_authority_e::full_source ||
        est.input_region.source_width != frame_width ||
        est.input_region.source_height != frame_height ||
        est.input_region.left != 0u || est.input_region.top != 0u ||
        est.input_region.right != frame_width ||
        est.input_region.bottom != frame_height
      ) {
        BOOST_LOG(error)
          << "sbs-bench: offline analysis produced a non-full-frame input region for frame "
          << output_id;
        return 6;
      }
      if (est.depth_setting != sbs_cfg.depth) {
        BOOST_LOG(error) << "sbs-bench: frame " << output_id
                         << " was laid out with another depth setting than the run's";
        return 6;
      }
      cuda_graph_captured = cuda_graph_captured || call_status.cuda_graph_active;
      ++tensorrt_enqueue_count;

      // Export one state sample for every source frame, even when --output-every skips composite
      // artifacts, without adding any synchronization or readback to production.
      if (whole_clip_mode) {
        const bool adaptive_state_readback_ready = defer_adaptive_state_readback ?
          queue_adaptive_state_readback(
            dev.Get(), ctx.Get(), est.depth_health_state.Get(), depth_health_state_stage
          ) :
          read_adaptive_state(
            dev.Get(), ctx.Get(), est.depth_health_state.Get(), depth_health_state_stage, words
          );
        if (!adaptive_state_readback_ready) {
          BOOST_LOG(error) << "sbs-bench: cannot read adaptive state for frame " << output_id;
          return 6;
        }
        if (!defer_adaptive_state_readback) {
          ++adaptive_state_frame_count;
        }
      } else {
        adaptive_state_words_t health_words {};
        if (!read_adaptive_state(dev.Get(), ctx.Get(), est.depth_health_state.Get(),
                                 depth_health_state_stage, health_words)) {
          BOOST_LOG(error) << "sbs-bench: cannot read depth-health state for frame " << output_id;
          return 6;
        }
        ++health_state_observations;
      }

      if (o.artifacts == artifact_mode_e::adaptive) {
        sbs_perf::tick();
        offline_sbs::completion_frame_t completed;
        completed.source = raw_source->header;
        completed.adaptive_state = words;
        completed.depth_updated = depth_updated;
        transport->completion.publish_frame(std::move(completed));
        processed_frame_count = fi + 1u;
        if (((fi + 1) % 20) == 0) {
          BOOST_LOG(info) << "sbs-bench: processed " << (fi + 1) << " follow frames";
        }
        continue;
      }

      // Sampling output must never sample the depth pipeline itself. Every source
      // frame above was inferred and consumed; only expensive composite/readback is skipped.
      if (fi % static_cast<std::size_t>(o.output_every) != 0u) {
        continue;
      }

      const auto comp_t0 = std::chrono::steady_clock::now();
      const bool time_warp = warp_disjoint && warp_start && warp_end;
      if (time_warp) {
        ctx->Begin(warp_disjoint.Get());
        ctx->End(warp_start.Get());
      }
      // The offline source is always the complete raster, so b3 covers the full-source region.
      const auto subtitle_render = host_pass::subtitle_constants(
        !est.subtitle_work_suppressed, input_color, est.input_region
      );
      const host_pass::frame_t production_frame {in_srv.Get(), est.final_parallax(), est.v2_state.Get()};
      const auto production_subtitles = host_pass::subtitle_inputs(est);
      // A conversion lays the letters over the scene as live. An evaluation picture is the scene
      // alone, so its metrics measure the depth; the qualification below adds the letters to a
      // picture of its own.
      const bool with_letters = o.follow && subtitle_draw_ready;
      // The edge prepass also needs b3's transfer mode when no letters are drawn.
      auto scene_constants = subtitle_render;
      if (!with_letters) scene_constants.enabled = 0u;
      if (FAILED(production_pass.upload_subtitle_constants(dev.Get(), ctx.Get(), scene_constants))) return 6;
      auto draw_command = production_pass.command(
        {sbs_rtv.Get(), vs.Get(), ps.Get(), vp, sampler.Get()},
        production_frame,
        &production_subtitles
      );
      if (with_letters &&
          !production_pass.prepare_letters(ctx.Get(), draw_command, subtitle_render, production_subtitles).groups &&
          !follow_subtitle_fallback_logged) {
        BOOST_LOG(warning) << "sbs-bench: letters unavailable, the scene is drawn without them";
        follow_subtitle_fallback_logged = true;
      }
      const auto edge_status = production_pass.prepare_soft_edges(dev.Get(), ctx.Get(), draw_command, est.input_region);
      if (edge_status != S_OK || !draw_command.soft_edges) {
        BOOST_LOG(error) << "sbs-bench: production soft-edge prepass unavailable";
        return 6;
      }
      if (!platf::dxgi::record_host_sbs_v2_draw(ctx.Get(), draw_command)) {
        BOOST_LOG(error) << "sbs-bench: production V2 draw operands are incomplete";
        return 6;
      }
      if (time_warp) {
        ctx->End(warp_end.Get());
        ctx->End(warp_disjoint.Get());
      }

      // Real composite-submission CPU cost. GPU warp time is captured separately below with D3D
      // timestamp queries; tick() advances the perf window.
      sbs_perf::add_sample_ms("sbs_composite_cpu", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - comp_t0).count());
      if (time_warp) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT timing = {};
        UINT64 start_tick = 0, end_tick = 0;
        ctx->Flush();
        const auto warp_timing_deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds {30};
        HRESULT warp_timing_status = S_FALSE;
        while (
          warp_timing_status == S_FALSE &&
          std::chrono::steady_clock::now() < warp_timing_deadline
        ) {
          warp_timing_status = ctx->GetData(
            warp_disjoint.Get(),
            &timing,
            sizeof(timing),
            D3D11_ASYNC_GETDATA_DONOTFLUSH
          );
          if (warp_timing_status == S_FALSE) {
            std::this_thread::sleep_for(std::chrono::microseconds {100});
          }
        }
        if (warp_timing_status != S_OK) {
          std::cerr << "Timed out or failed while reading the bounded offline warp GPU timer.\n";
          return 7;
        }
        const HRESULT hs = ctx->GetData(
          warp_start.Get(),
          &start_tick,
          sizeof(start_tick),
          D3D11_ASYNC_GETDATA_DONOTFLUSH
        );
        const HRESULT he = ctx->GetData(
          warp_end.Get(),
          &end_tick,
          sizeof(end_tick),
          D3D11_ASYNC_GETDATA_DONOTFLUSH
        );
        if (hs != S_OK || he != S_OK) {
          std::cerr << "Offline warp timestamp queries were not ready with their disjoint owner.\n";
          return 7;
        }
        if (!timing.Disjoint && timing.Frequency > 0 && end_tick >= start_tick) {
          sbs_perf::add_sample_ms("warp_infer", (double) (end_tick - start_tick) * 1000.0 / (double) timing.Frequency);
        }
      }
      sbs_perf::tick();

      if (o.artifacts == artifact_mode_e::evaluation) {
        // Offline-only mask pass, deliberately outside the production warp timestamp/CPU sample.
        // Red marks places beside the picture, where the draw repeats its edge. Green is letter,
        // so it stays empty for these pictures of the scene alone.
        auto diagnostic_draw = draw_command;
        diagnostic_draw.render_targets[0] = warp_mask_rtv.Get();
        diagnostic_draw.pixel_shader = mask_ps.Get();
        if (!platf::dxgi::record_host_sbs_v2_draw(ctx.Get(), diagnostic_draw)) return 6;

        // Offline-only exact inverse-warp mapping. This deliberately repeats the production
        // lookup after timing has ended: metric labels receive the shader's actual sampled
        // source place instead of estimating correspondence again from the rendered colors.
        diagnostic_draw.render_targets[0] = warp_mapping_rtv.Get();
        diagnostic_draw.pixel_shader = mapping_ps.Get();
        if (!platf::dxgi::record_host_sbs_v2_draw(ctx.Get(), diagnostic_draw)) return 6;

        const auto mapping_name = "warp_map_" + output_id + ".f32";
        if (!dump_float_texture(dev.Get(), ctx.Get(), warp_mapping_tex.Get(), DXGI_FORMAT_R32G32_FLOAT,
                                fs::path(o.out) / mapping_name, warp_mapping_stage)) {
          BOOST_LOG(error) << "sbs-bench: failed writing " << mapping_name;
          return 6;
        }
        if (!dump_bgra8_texture(dev.Get(), ctx.Get(), warp_mask_tex.Get(),
                                fs::path(o.out) / ("warp_mask_" + output_id + ".png"), warp_mask_stage)) {
          return 6;
        }
        if (with_letters || !scene_taps.capture(dev.Get(), ctx.Get(), diagnostic_draw, o.out, output_id)) {
          BOOST_LOG(error) << "sbs-bench: failed to record scene samples for " << output_id;
          return 6;
        }
      }

      if (o.text_mask_qualification) {
        if (!est.completed_frame_valid || est.completed_frame_id != global_sequence || est.publication.frame_id != global_sequence || est.publication.observation_timestamp_us != observation_timestamp_us || exact_source_sha256.empty()) {
          BOOST_LOG(error) << "sbs-bench: text mask qualification cannot attribute the current source";
          return 6;
        }
        if (!qualified_sbs_tex) {
          D3D11_TEXTURE2D_DESC desc {};
          sbs_tex->GetDesc(&desc);
          if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || FAILED(dev->CreateTexture2D(&desc, nullptr, &qualified_sbs_tex)) || FAILED(dev->CreateRenderTargetView(qualified_sbs_tex.Get(), nullptr, &qualified_sbs_rtv))) {
            BOOST_LOG(error) << "sbs-bench: text mask qualification SDR target unavailable";
            return 6;
          }
        }
        subtitle_qualification::evidence_t evidence;
        std::string qualification_error;
        if (FAILED(production_pass.upload_subtitle_constants(dev.Get(), ctx.Get(), subtitle_render))) return 6;
        auto qualified_draw = production_pass.command(
          {qualified_sbs_rtv.Get(), vs.Get(), ps.Get(), vp, sampler.Get()}, production_frame, &production_subtitles);
        qualified_draw.soft_edges = draw_command.soft_edges;
        if (!subtitle_qualification::record(dev.Get(), ctx.Get(), production_pass, qualified_draw, est,
                                            subtitle_render, evidence, qualification_error)) {
          BOOST_LOG(error) << "sbs-bench: text mask draw qualification failed: " << qualification_error;
          return 6;
        }
        // These synchronous evidence copies are outside ordinary timing and metric artifacts.
        // They describe the actual selected draw.
        observe_publications();
        if (!device_conditional_publication || !models::host_sbs_gpu_completion_receipt::matches_publication(*device_conditional_publication, est.publication) || !estimator->publication_is_current(est.publication) || device_conditional_publication->depth != models::host_sbs_gpu_completion_receipt::depth_disposition_e::infer || !device_conditional_publication->depth_cache_authorized() || !device_conditional_publication->subtitle_is_current()) {
          BOOST_LOG(error) << "sbs-bench: text mask qualification evidence lacks its current authenticated completion receipt";
          return 6;
        }
        const auto evidence_directory = fs::path("text-mask") / ("frame_" + output_id);
        fs::create_directories(fs::path(o.out) / evidence_directory, ec);
        if (ec) {
          return 6;
        }
        const auto relative_output = evidence_directory / "sbs.png";
        if (!dump_bgra8_texture(dev.Get(), ctx.Get(), qualified_sbs_tex.Get(), fs::path(o.out) / relative_output, qualified_sbs_stage)) {
          return 6;
        }
        const auto output_digest = sha256_file_hex(fs::path(o.out) / relative_output);
        if (output_digest.empty()) {
          return 6;
        }
        // One texture of the evidence: its file, its record and its texels.
        const auto export_texture = [&]<class Value>(std::vector<Value> &texels, nlohmann::json &record, ID3D11ShaderResourceView *view,
                                                     DXGI_FORMAT format, const char *name, const char *encoding,
                                                     std::array<UINT, 4u> rect, ComPtr<ID3D11Texture2D> &stage) {
          texels = export_native_texture<Value>(dev.Get(), ctx.Get(), view, format, encoding, fs::path(o.out),
                                                evidence_directory / name, rect, stage, record);
          if (texels.empty()) {
            BOOST_LOG(error) << "sbs-bench: text mask qualification cannot export " << name;
          }
          return !texels.empty();
        };
        // Preserve the literal t3 input of group preparation.
        // This is the native source crop, with no projection, filtering or CPU mask recreation.
        const auto mask_height = models::text_mask_source_crop_height(frame_width, frame_height);
        const std::array<UINT, 4u> mask_rect {0u, frame_height - mask_height, frame_width, frame_height};
        std::vector<std::uint32_t> marks, words_read;
        nlohmann::json selected_mask, alpha8;
        if (!export_texture(marks, selected_mask, est.text_matte.Get(), DXGI_FORMAT_R32_UINT,
                            "selected.u32", "r32_uint_little_endian_0_1_or_2", mask_rect, qualified_mask_stage)) {
          return 6;
        }
        // Observe existing producer buffers only after this exact selected completed draw.
        // AddRef retains storage, so serialize copies before another source is admitted.
        const auto stages = estimator->text_protection_diagnostic_views_for_evaluation(
          est.completed_frame_id,
          est.publication.observation_timestamp_us
        );
        if (!stages || stages->model_frame != est.completed_frame_id || stages->model_observation_us != est.publication.observation_timestamp_us || stages->text_matte.Get() != est.text_matte.Get()) {
          BOOST_LOG(error) << "sbs-bench: producer diagnostics lost their exact completed selected role";
          return 6;
        }
        if (!export_texture(words_read, alpha8, stages->alpha8.Get(), DXGI_FORMAT_R32_UINT,
                            "alpha8.u32", "r32_uint_little_endian_alpha8", mask_rect, qualified_mask_stage)) {
          return 6;
        }
        // The step record: whether the mask network ran for this observation.
        const auto step_path = evidence_directory / "step.u32";
        std::array<std::uint32_t, models::host_sbs_text_protection::step_bytes / 4u> step {};
        const std::string_view step_record {reinterpret_cast<const char *>(step.data()), sizeof(step)};
        if (!readback::read_words(dev.Get(), ctx.Get(), stages->work.Get(), evidence_buffer_stage, step) ||
            !publish_bytes_atomically(fs::path(o.out) / step_path, step_record)) {
          BOOST_LOG(error) << "sbs-bench: the text protection's step record is unavailable";
          return 6;
        }
        // The identity the draw read says the matte and the scene of this observation can be used,
        // and the step record says the mask network ran for it.
        namespace identity_layout = models::host_sbs_text_protection::layout;
        if (evidence.identity[identity_layout::TEXT_IDENTITY_CURRENT_WORD] != 1u ||
            evidence.identity[models::depth_coordinate_v2::text_identity_matte_valid_word] != 1u ||
            evidence.identity[identity_layout::TEXT_IDENTITY_SCENE_READY_WORD] != 1u ||
            step[0u] != models::host_sbs_text_protection::step_current) {
          BOOST_LOG(error) << "sbs-bench: the draw did not bind a current text mask";
          return 6;
        }

        // What the letters were drawn from, by the names of Dump 3D.
        const std::array<UINT, 4u> source_rect {0u, 0u, frame_width, frame_height};
        std::vector<std::uint32_t> letter_map;
        std::vector<std::uint8_t> letter_ink, letter_behind;
        nlohmann::json letters;
        if (!export_texture(letter_map, letters["map"], evidence.letters[0], DXGI_FORMAT_R32_UINT, "letter_map.u32",
                            "r32_uint_little_endian_text_number_plus_one_left_eye_above_right",
                            {0u, 0u, (frame_width + 1u) / 2u, (frame_height + 1u) / 2u * 2u}, letter_stages[0]) ||
            !export_texture(letter_ink, letters["ink"], evidence.letters[1], DXGI_FORMAT_R8_UNORM, "letter_ink.u8",
                            "r8_unorm_opacity", source_rect, letter_stages[1]) ||
            !export_texture(letter_behind, letters["behind"], evidence.letters[2], DXGI_FORMAT_R8G8B8A8_UNORM, "letter_behind.bin",
                            "r8g8b8a8_unorm_colour_times_alpha", source_rect, letter_stages[2])) {
          return 6;
        }
        const auto letter_shifts = readback::contents<float>(
          dev.Get(), ctx.Get(), readback::source_of<ID3D11Buffer>(evidence.letters[3]).Get(), letter_shift_stage);
        const auto &grid = evidence.grid;
        const std::array<UINT, 4u> grid_rect {0u, 0u, grid.columns, grid.rows};
        const auto labels = readback::texels<std::uint32_t>(dev.Get(), ctx.Get(), grid.groups, DXGI_FORMAT_R32_UINT, group_stage);

        // Judge the picture with letters against the ordinary one, which is the scene alone.
        const auto scene = readback::texels<std::uint8_t>(dev.Get(), ctx.Get(), sbs_tex.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, qualified_sbs_stage);
        const auto drawn = readback::texels<std::uint8_t>(dev.Get(), ctx.Get(), qualified_sbs_tex.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, qualified_sbs_stage);
        const auto places = readback::texels<float>(dev.Get(), ctx.Get(), warp_mapping_tex.Get(), DXGI_FORMAT_R32G32_FLOAT, warp_mapping_stage);
        subtitle_qualification::findings_t findings;
        if (labels.empty() || letter_shifts.empty() ||
            !subtitle_qualification::check_picture({
                .width = frame_width,
                .height = frame_height,
                .packed_width = sbs_w,
                .packed_height = sbs_h,
                .content_scale_x = resolved_output_geometry->content_scale_x,
                .content_scale_y = resolved_output_geometry->content_scale_y,
                .source = img.bgra,
                .scene = scene,
                .drawn = drawn,
                .places = places,
                .marks = marks,
                .map = letter_map,
                .ink = letter_ink,
                .behind = letter_behind,
                .shifts = letter_shifts,
                .text_found = std::ranges::any_of(labels, [](const std::uint32_t label) { return label != 0u; }),
              }, findings, qualification_error)) {
          BOOST_LOG(error) << "sbs-bench: the letters of frame " << output_id << " are wrong: "
                           << (qualification_error.empty() ? "their evidence cannot be read" : qualification_error);
          return 6;
        }
        const auto shifts_path = evidence_directory / "letter_shifts.f32";
        const auto shifts_record = bytes_of(letter_shifts).substr(0u, findings.texts * 4u * sizeof(float));
        if (!publish_bytes_atomically(fs::path(o.out) / shifts_path, shifts_record)) {
          return 6;
        }
        letters["shifts"] = {{"file", shifts_path.generic_string()}, {"sha256", sha256_hex(shifts_record)},
                             {"count", findings.texts}, {"byte_count", shifts_record.size()},
                             {"format", "float32_little_endian_left_xy_right_xy_source_pixels"}};

        const auto &publication = est.publication;
        if (o.text_groups) {
          const auto content = est.field_content;
          nlohmann::json group_labels, coverage;
          if (!export_texture(words_read, group_labels, grid.groups, DXGI_FORMAT_R32_UINT, "groups.u32",
                              "r32_uint_little_endian_block_id", grid_rect, group_stage) ||
              !export_texture(words_read, coverage, grid.coverage, DXGI_FORMAT_R32_UINT, "coverage.u32",
                              "r32_uint_little_endian_depth_bits_4x4", grid_rect, group_stage)) {
            return 6;
          }
          grouped_frames.push_back({
            {"completed_frame_id", est.completed_frame_id}, {"observation_timestamp_us", publication.observation_timestamp_us},
            {"source_snapshot_sha256", exact_source_sha256}, {"selected_mask_sha256", selected_mask["sha256"]},
            {"field_size", {est.field_width, est.field_height}},
            {"field_content", {content.left, content.top, content.right, content.bottom}},
            {"labels", std::move(group_labels)}, {"coverage", std::move(coverage)}
          });
        }
        qualified_text_mask_frames.push_back({
          {"observation_ordinal", global_sequence}, {"source_file", current_frame.filename().string()},
          {"source_file_id", output_id}, {"source_snapshot_sha256", exact_source_sha256}, {"source_size", {frame_width, frame_height}},
          {"completed_frame_id", est.completed_frame_id}, {"observation_timestamp_us", publication.observation_timestamp_us},
          {"transaction_token", publication.transaction_token}, {"analysis_generation", publication.analysis_generation},
          {"text_identity", evidence.identity},
          {"branch", findings.texts ? "active" : "empty"}, {"step", step},
          {"step_buffer", {{"file", step_path.generic_string()}, {"sha256", sha256_hex(step_record)},
            {"word_count", step.size()}, {"byte_count", sizeof(step)}, {"format", "uint32-little-endian"}}},
          {"selected_mask", std::move(selected_mask)}, {"alpha8", std::move(alpha8)},
          {"letters", std::move(letters)},
          {"picture_check", {{"texts", findings.texts}, {"scene_pixels", findings.scene_pixels},
            {"letter_pixels", findings.letter_pixels}, {"behind_pixels", findings.behind_pixels},
            {"letter_error_codes", findings.letter_error}, {"behind_error_codes", findings.behind_error}}},
          {"output_file", relative_output.generic_string()}, {"output_sha256", output_digest},
          {"output_size", {sbs_w, sbs_h}},
          {"renderer", "ordinary-v2"}, {"group_shader_sha256", text_groups.closure()}
        });
      }

      // Convert Video hands the packed frame to the worker, HDR as linear scRGB FP16. Evaluation
      // writes SDR PNG.
      ctx->CopyResource(sbs_stage.Get(), sbs_tex.Get());
      D3D11_MAPPED_SUBRESOURCE m = {};
      bool output_completed = false;
      std::optional<post_render_frame_t> asynchronous_output;
      if (SUCCEEDED(ctx->Map(sbs_stage.Get(), 0, D3D11_MAP_READ, 0, &m))) {
        bool frame_written = false;
        if (hdr_source) {
          const auto pixels = static_cast<std::uint64_t>(sbs_w) * sbs_h;
          if (pixels > std::numeric_limits<std::size_t>::max() / 4u ||
              m.RowPitch < static_cast<std::size_t>(sbs_w) * 4u *
                             sizeof(std::uint16_t)) {
            ctx->Unmap(sbs_stage.Get(), 0);
            BOOST_LOG(error) << "sbs-bench: invalid HDR SBS staging layout";
            return 6;
          }
          post_render_frame_t frame;
          frame.processed_count = fi + 1u;
          frame.output_id = output_id;
          frame.width = sbs_w;
          frame.height = sbs_h;
          frame.hdr = true;
          frame.rgba16.resize(static_cast<std::size_t>(pixels) * 4u);
          for (UINT y = 0; y < sbs_h; ++y) {
            std::memcpy(
              frame.rgba16.data() +
                static_cast<std::size_t>(y) * sbs_w * 4u,
              static_cast<const std::uint8_t *>(m.pData) +
                static_cast<std::size_t>(y) * m.RowPitch,
              static_cast<std::size_t>(sbs_w) * 4u *
                sizeof(std::uint16_t)
            );
          }
          asynchronous_output.emplace(std::move(frame));
          frame_written = true;
          ctx->Unmap(sbs_stage.Get(), 0);
        } else {
          std::vector<uint8_t> buf((size_t) sbs_w * sbs_h * 4);
          for (UINT y = 0; y < sbs_h; y++) {
            memcpy(&buf[(size_t) y * sbs_w * 4], (uint8_t *) m.pData + (size_t) y * m.RowPitch, sbs_w * 4);
          }
          ctx->Unmap(sbs_stage.Get(), 0);
          if (asynchronous_follow_conversion) {
            post_render_frame_t frame;
            frame.processed_count = fi + 1u;
            frame.output_id = output_id;
            frame.width = sbs_w;
            frame.height = sbs_h;
            frame.bgra = std::move(buf);
            asynchronous_output.emplace(std::move(frame));
            frame_written = true;
          } else {
            char name[64];
            snprintf(name, sizeof(name), "sbs_%s.png", output_id.c_str());
            frame_written = save_png(fs::path(o.out) / name, sbs_w, sbs_h, buf);
          }
        }
        if (frame_written) {
          written++;
          output_completed = true;
        }
        if (o.artifacts == artifact_mode_e::evaluation) {
          const auto depth_name = "depth_" + output_id + ".png";
          if (!dump_raw_model_depth_png(dev.Get(), ctx.Get(), est.raw_model_depth.Get(),
                                        est.raw_width, est.raw_height,
                                        fs::path(o.out) / depth_name, raw_depth_stage)) {
            BOOST_LOG(error) << "sbs-bench: failed writing " << depth_name;
            return 6;
          }
          const auto field = models::host_sbs_eye_field::companions(est.final_parallax());
          const std::array drawn_views {est.final_parallax(), field.eyes.Get(), field.rows.Get()};
          for (std::size_t index = 0; index < drawn_fields.size(); ++index) {
            auto &drawn_field = drawn_fields[index];
            const auto texture = readback::source_of<ID3D11Texture2D>(drawn_views[index]);
            D3D11_TEXTURE2D_DESC desc {};
            if (texture) {
              texture->GetDesc(&desc);
            }
            const std::array<UINT, 2> size {desc.Width, desc.Height};
            const auto name = drawn_field.name + ("_" + output_id) + ".f32";
            if ((drawn_field.size[0] && drawn_field.size != size) ||
                !dump_float_texture(dev.Get(), ctx.Get(), texture.Get(), DXGI_FORMAT_R32_FLOAT,
                                    fs::path(o.out) / name, drawn_field.stage)) {
              BOOST_LOG(error) << "sbs-bench: failed writing " << name;
              return 6;
            }
            drawn_field.size = size;
          }
          // The record of the picture the fields were made from. A picture without a valid depth is
          // drawn flat, which is nothing to score. An inferred picture owns its depth, a kept
          // depth names the earlier picture it was made from.
          namespace depth_contract = models::depth_coordinate_v2;
          depth_state_words_t depth_state {};
          if (!readback::read_words(dev.Get(), ctx.Get(), readback::source_of<ID3D11Buffer>(est.v2_state.Get()).Get(),
                                    depth_state_stage, depth_state) ||
              !depth_contract::state_words_are_valid(depth_state) || !depth_contract::state_is_authorised(depth_state) ||
              std::bit_cast<float>(depth_state[depth_contract::state_in_front]) != sbs_cfg.depth.front ||
              std::bit_cast<float>(depth_state[depth_contract::state_behind]) != sbs_cfg.depth.behind ||
              depth_contract::state_clock(depth_state) > observation_timestamp_us ||
              (!o.device_conditional_replay && depth_contract::state_clock(depth_state) != observation_timestamp_us)) {
            BOOST_LOG(error) << "sbs-bench: frame " << output_id << " has no valid depth of its own";
            return 6;
          }
          if (!publish_json_atomically(fs::path(o.out) / ("v2_state_" + output_id + ".json"), depth_state_json(depth_state))) {
            BOOST_LOG(error) << "sbs-bench: cannot write the depth state of frame " << output_id;
            return 6;
          }
          char rname[64];
          snprintf(rname, sizeof(rname), "raw_%s.f32", output_id.c_str());
          if (!dump_float_buffer(
                dev.Get(),
                ctx.Get(),
                est.raw_model_depth.Get(),
                static_cast<std::size_t>(est.raw_width) *
                  static_cast<std::size_t>(est.raw_height),
                fs::path(o.out) / rname,
                raw_depth_stage
              )) {
            BOOST_LOG(error) << "sbs-bench: failed writing " << rname;
            return 6;
          }
          if (!raw_shape_written) {
            raw_shape_written = publish_json_atomically(fs::path(o.out) / "raw_shape.json", {
              {"schema", 1u},
              {"width", est.raw_width},
              {"height", est.raw_height},
              {"dtype", "float32-le"},
              {"layout", "row-major"},
              {"stage", "raw model output before the depth field"},
            });
            if (!raw_shape_written) {
              BOOST_LOG(error) << "sbs-bench: cannot write raw_shape.json";
              return 6;
            }
          }
        }
      }
      if (defer_adaptive_state_readback) {
        if (!output_completed) {
          BOOST_LOG(error)
            << "sbs-bench: required SBS readback did not complete for frame "
            << output_id;
          return 6;
        }
        if (!map_adaptive_state_readback(ctx.Get(), depth_health_state_stage.Get(), words)) {
          BOOST_LOG(error)
            << "sbs-bench: cannot map deferred adaptive state for frame "
            << output_id;
          return 6;
        }
        if (asynchronous_follow_conversion) {
          if (!asynchronous_output || !post_render_pipeline) {
            BOOST_LOG(error)
              << "sbs-bench: asynchronous conversion lost its output snapshot for frame "
              << output_id;
            return 6;
          }
          asynchronous_output->adaptive_state = words;
          asynchronous_output->raw_header = raw_source->header;
          try {
            post_render_pipeline->submit(std::move(*asynchronous_output));
          } catch (const std::exception &exception) {
            BOOST_LOG(error) << "sbs-bench: bounded post-render pipeline failed: "
                             << exception.what();
            return 10;
          }
        }
      }
      processed_frame_count = fi + 1u;
      if (((fi + 1) % 20) == 0) {
        BOOST_LOG(info) << "sbs-bench: processed " << (fi + 1)
                        << (o.follow ? " follow frames" :
                                       "/" + std::to_string(frames.size()));
      }
    }

    if (post_render_pipeline) {
      try {
        post_render_pipeline->finish();
      } catch (const std::exception &exception) {
        BOOST_LOG(error) << "sbs-bench: bounded post-render pipeline failed: "
                         << exception.what();
        return 10;
      }
    }

    if (o.device_conditional_replay) {
      if (
        !est.completed_frame_valid || !est.gpu_trace_ring ||
        !est.gpu_trace_provenance ||
        est.gpu_trace_provenance->source_closure_schema !=
          models::host_sbs_shader_cache::source_closure_schema ||
        est.gpu_trace_provenance->source_compile_flags !=
          models::host_sbs_shader_cache::shader_compile_flags ||
        est.gpu_trace_provenance->source_macro_count != 0u ||
        est.gpu_trace_provenance->source_closure_sha256 !=
          models::host_sbs_shader_cache::gpu_trace_source_closure_sha256 ||
        !read_gpu_trace_ring(
          dev.Get(),
          ctx.Get(),
          est.gpu_trace_ring.Get(),
          device_conditional_trace_stage,
          device_conditional_trace_words
        )
      ) {
        BOOST_LOG(error)
          << "sbs-bench: device-conditional replay did not publish a current, readable GPU "
             "trace ring";
        return 8;
      }
      const auto trace_domain = models::near_identical_input_domain_tag(
        est.input_region,
        est.color_space,
        static_cast<std::uint32_t>(est.raw_width),
        static_cast<std::uint32_t>(est.raw_height)
      );
      gpu_trace_replay_summary_t trace_summary;
      if (!validate_complete_gpu_trace_replay(
            device_conditional_trace_words,
            observation_timestamps,
            processed_frame_count,
            device_conditional_force_submissions,
            device_conditional_gpu_submissions,
            est.completed_frame_id,
            est.input_region.analysis_generation,
            trace_domain,
            est.input_region.source_width,
            est.input_region.source_height,
            static_cast<std::uint32_t>(est.field_width),
            static_cast<std::uint32_t>(est.field_height),
            completion.input_domain_reset,
            trace_summary
          )) {
        BOOST_LOG(error)
          << "sbs-bench: device-conditional replay GPU trace is incomplete, torn, or "
             "inconsistent with the submitted frame sequence";
        return 8;
      }
      const fs::path raw_trace_path =
        fs::path(o.out) / "device_conditional_gpu_trace_ring.u32";
      std::ofstream raw_trace(raw_trace_path, std::ios::binary | std::ios::trunc);
      raw_trace.write(
        reinterpret_cast<const char *>(device_conditional_trace_words.data()),
        static_cast<std::streamsize>(
          device_conditional_trace_words.size() * sizeof(std::uint32_t)
        )
      );
      raw_trace.flush();
      if (!raw_trace.good()) {
        BOOST_LOG(error)
          << "sbs-bench: cannot write device-conditional GPU trace ring";
        return 8;
      }

      using namespace models::host_sbs_gpu_trace;
      const nlohmann::ordered_json replay_trace_contract {
        {"schema", 5},
        {"role", "shared production estimator joint analysis refresh; offline ordered full-frame admission"},
        {"raw_trace", raw_trace_path.filename().string()},
        {"ring", {
          {"schema", ring_schema},
          {"tag", ring_tag},
          {"capacity", capacity},
          {"record_words", record_word_count},
          {"committed_count", trace_summary.committed_count},
          {"next_sequence", trace_summary.next_sequence},
        }},
        {"capture_match", {
          {"matched_frame_id", est.completed_frame_id},
          {"analysis_generation", est.input_region.analysis_generation},
          {"source_width", est.input_region.source_width},
          {"source_height", est.input_region.source_height},
          {"field_width", est.field_width},
          {"field_height", est.field_height},
          {"domain_tag", trace_domain},
          {"input_domain_reset", completion.input_domain_reset},
        }},
        {"submission_counts", {
          {"force", device_conditional_force_submissions},
          {"gpu_undecided", device_conditional_gpu_submissions},
        }},
        {"authenticated_device_dispositions", {
          {"infer", trace_summary.depth_infer},
          {"reuse", trace_summary.depth_reuse},
        }},
        {"authenticated_subtitle_dispositions", {
          {"suppressed", trace_summary.subtitle_suppressed},
          {"optional_text_mask", trace_summary.optional_text_mask},
          {"abstention", trace_summary.subtitle_abstention},
        }},
        {"per_frame_artifact_scope", {
          {"current_output", "sbs_*.png with the fields it was drawn from: base_parallax_*.f32, eye_shifts_*.f32, shown_rows_*.f32 and v2_state_*.json"},
          {"branch_dependent", "depth_*.png and raw_*.f32 are current on infer and retained from the last infer on reuse; the clock in v2_state_*.json is the observation time of the frame they belong to"},
          {"do_not_interpret_as", "current-frame DAV2 inference evidence without the authenticated trace disposition"},
        }},
        {"gpu_trace_source", {
          {"closure_schema", est.gpu_trace_provenance->source_closure_schema},
          {"compile_flags", est.gpu_trace_provenance->source_compile_flags},
          {"macro_count", est.gpu_trace_provenance->source_macro_count},
          {"closure_sha256", est.gpu_trace_provenance->source_closure_sha256},
        }},
      };
      if (!publish_json_atomically(fs::path(o.out) / "device_conditional_replay.json", replay_trace_contract)) {
        BOOST_LOG(error)
          << "sbs-bench: cannot write device-conditional replay metadata";
        return 8;
      }
    }

    if (o.follow && processed_frame_count != o.follow_count) {
      BOOST_LOG(error) << "sbs-bench: follow sequence did not finish at the producer frame_count";
      return 10;
    }
    const std::size_t completed_frame_count =
      o.follow ? processed_frame_count : frames.size();
    if (o.text_mask_qualification) {
      wchar_t module[32768] {};
      const auto length = GetModuleFileNameW(nullptr, module, static_cast<DWORD>(std::size(module)));
      const auto executable_digest = length != 0u && length < std::size(module) ?
                                       sha256_file_hex(fs::path(module)) :
                                       std::string {};
      const auto copied_timeline = fs::path(o.out) / "text-mask" / "observation.timeline";
      fs::copy_file(o.observation_timeline, copied_timeline, fs::copy_options::none, ec);
      if (ec || executable_digest.empty() || qualified_text_mask_frames.size() != completed_frame_count || sha256_file_hex(copied_timeline) != observation_timeline_sha256 || !est.raw_model_provenance) {
        BOOST_LOG(error) << "sbs-bench: cannot publish incomplete text mask qualification";
        return 8;
      }
      if (o.text_groups && (grouped_frames.size() != completed_frame_count ||
          !publish_json_atomically(fs::path(o.out) / "text_groups.json", {
            {"schema", 3u}, {"shader_source_closure_sha256", text_groups.closure()},
            {"minimum_depth_cells", models::host_sbs_text_groups::minimum_depth_cells},
            {"executable_sha256", executable_digest}, {"frames", grouped_frames}
          }))) {
        BOOST_LOG(error) << "sbs-bench: could not publish text group evidence";
        return 8;
      }
      if (!publish_json_atomically(fs::path(o.out) / "text_mask_qualification.json", {
            {"schema", 12u}, {"status", "COMPLETE"},
            {"role", "file-fed-actual-completed-text-mask"},
            {"source_transfer", "encoded-srgb"}, {"frame_count", completed_frame_count}, {"executable_sha256", executable_digest},
            {"observation_timeline", {"text-mask/observation.timeline", observation_timeline_sha256}},
            {"model", {{"network_onnx", models::text_mask_model_artifact_onnx_sha256},
                       {"cutoff_alpha8", models::host_sbs_text_mask::cutoff_alpha8}}},
            {"frames", qualified_text_mask_frames}
          })) {
        BOOST_LOG(error) << "sbs-bench: cannot publish complete text mask evidence";
        return 8;
      }
    }
    if (convex2x_runtime_provenance) {
      if (convex2x_diagnostic_frame_count != completed_frame_count ||
          !est.raw_model_provenance) {
        BOOST_LOG(error)
          << "sbs-bench: fused single-high diagnostics do not exactly cover the completed frame set";
        return 8;
      }
      const auto &runtime = *convex2x_runtime_provenance;
      const auto &raw_provenance = *est.raw_model_provenance;
      nlohmann::ordered_json diagnostics = {
        {"schema", 2u},
        {"authority", {
          {"role", "authenticated-single-high-model-io"},
          {"live_geometry_source", "refined_depth"},
          {"scoring_depth_source", "raw_<frame-id>.f32"},
          {"coarse_dav2_public_binding", false},
        }},
        {"same_frame_binding", "completed_frame_id-to-decimal-frame-id"},
        {"frame_count", convex2x_diagnostic_frame_count},
        {"model_input", {
          {"width", convex2x_high_width},
          {"height", convex2x_high_height},
          {"tensor_shape_nchw", {
            1u, 3u, convex2x_high_height, convex2x_high_width
          }},
          {"dtype", "float32-le"},
          {"layout", "nchw-contiguous"},
          {"file_pattern", "model_input_<frame-id>.f32"},
          {"stage", "sole fused ONNX high-resolution pixel_values binding after authenticated preprocess"},
        }},
        {"refined_depth", {
          {"width", convex2x_high_width},
          {"height", convex2x_high_height},
          {"tensor_shape_nchw", {
            1u, 1u, convex2x_high_height, convex2x_high_width
          }},
          {"dtype", "float32-le"},
          {"layout", "nchw-contiguous"},
          {"file_pattern", "raw_<frame-id>.f32"},
          {"stage", "sole fused ONNX refined_depth binding and live high-resolution depth source"},
        }},
        {"diagnostic_aliases", {
          {"model_input_primary", "model_input_snapshot"},
          {"model_input_compatibility_alias", "guidance_model_input_snapshot"},
          {"refined_depth_primary", "raw_model_depth_snapshot"},
          {"refined_depth_compatibility_alias", "refined_model_depth_snapshot"},
          {"gpu_resource_policy", "compatibility-aliases-reference-primary-resources"},
          {"duplicate_gpu_resources", false},
        }},
        {"composite_runtime_provenance", {
          {"model", runtime.model},
          {"onnx_sha256", runtime.onnx_sha256},
          {"embedded_dav2_onnx_sha256", runtime.embedded_dav2_onnx_sha256},
          {"zipdepth_checkpoint_sha256", runtime.zipdepth_checkpoint_sha256},
          {"guidance_preprocess_source_closure_sha256",
           runtime.guidance_preprocess_source_closure_sha256},
          {"engine_recipe", runtime.engine_recipe},
          {"engine_artifact", runtime.engine_artifact},
          {"active_engine_manifest", runtime.active_engine_manifest},
        }},
        {"embedded_dav2_provenance", {
          {"model", raw_provenance.depth_model},
          {"depth_model_url", raw_provenance.depth_model_url},
          {"onnx_sha256", raw_provenance.onnx_sha256},
          {"preprocess_profile", raw_provenance.preprocess_profile},
          {"preprocess_source_closure_sha256",
           raw_provenance.preprocess_source_closure_sha256},
        }},
      };
      const std::string serialized = diagnostics.dump(2) + '\n';
      convex2x_diagnostics_sha256 = sha256_hex(serialized);
      std::ofstream diagnostics_stream(
        fs::path(o.out) / convex2x_diagnostics_filename,
        std::ios::binary | std::ios::trunc
      );
      diagnostics_stream.write(
        serialized.data(),
        static_cast<std::streamsize>(serialized.size())
      );
      diagnostics_stream.flush();
      if (!diagnostics_stream.good()) {
        BOOST_LOG(error)
          << "sbs-bench: cannot write the fused single-high shape/provenance sidecar";
        return 8;
      }
    }
    if (o.artifacts == artifact_mode_e::evaluation && !warp_mapping_shape_written) {
      BOOST_LOG(error) << "sbs-bench: no warp mapping shape contract was written";
      return 8;
    }
    if (!whole_clip_mode && health_state_observations != completed_frame_count) {
      BOOST_LOG(error) << "sbs-bench: depth-health state did not cover every source observation";
      return 8;
    }

    // Existing evaluation readbacks have completed the last rendered frame. Make one final
    // nonblocking receipt poll; missing records remain visible rather than adding a GPU wait.
    observe_publications();
    if (!publish_json_atomically(fs::path(o.out) / "publication_receipts.json", {
          {"schema", 2u},
          {"submitted", publication_transport.submitted},
          {"skipped", publication_transport.skipped},
          {"decoded", publication_transport.decoded},
          {"decode_failed", publication_transport.decode_failed},
          {"decoded_infer", publication_receipt_infer},
          {"decoded_reuse", publication_receipt_reuse},
          {"geometry_valid", publication_receipt_geometry_valid},
          {"depth_owner_valid", publication_receipt_owner_valid},
          {"matching_current_publication", publication_receipt_current},
          {"stale_publication", publication_receipt_stale},
          {"failure_polls", publication_receipt_failures},
        })) {
      BOOST_LOG(error) << "sbs-bench: cannot write publication_receipts.json";
      return 8;
    }
    BOOST_LOG(info) << "sbs-bench: publication receipts infer/reuse/current/stale/failure="
                    << publication_receipt_infer << '/' << publication_receipt_reuse << '/'
                    << publication_receipt_current << '/' << publication_receipt_stale << '/'
                    << publication_receipt_failures;
    sbs_perf::dump_json((fs::path(o.out) / "sbs_perf.json").string());
    if (o.artifacts == artifact_mode_e::evaluation) {
      if (!est.raw_model_provenance || est.raw_width <= 0 || est.raw_height <= 0) {
        BOOST_LOG(error)
          << "sbs-bench: ordinary evaluation completed without exact raw-model provenance";
        return 8;
      }
      // Machine-readable execution contract. Evaluation must not scrape human log prose.
      namespace depth_contract = models::depth_coordinate_v2;
      nlohmann::ordered_json contract {
        {"schema", o.device_conditional_replay ? adaptive_replay_contract_schema :
                   o.device_conditional_replay_control ? adaptive_control_contract_schema : evaluation_contract_schema},
        {"model", model.name},
        {"depth_step", o.device_conditional_replay ? "gpu-device-conditional" :
                       o.device_conditional_replay_control ? "force-current-adaptive-replay" : "current-once"},
        // With reuse the card decides anew at every picture.
        {"depth_reuse_interval", o.device_conditional_replay ? nlohmann::ordered_json {} : nlohmann::ordered_json(effective_depth_every)},
        {"depth_setting", {
          {"in_front", est.depth_setting.front},
          {"behind", est.depth_setting.behind},
        }},
        {"observation_timeline", {
          {"schema", models::host_sbs_observation_timeline::schema},
          {"timestamp_unit", "monotonic-source-us-plus-one"},
          {"count", observation_timestamps.size()},
          {"sha256", observation_timeline_sha256},
        }},
      };
      if (o.device_conditional_replay) {
        contract["device_conditional_replay"] = {
          {"enabled", true},
          {"scope", "shared estimator joint analysis refresh; offline full-frame admission"},
          {"bootstrap", "force-infer"},
          {"followup", "known-publication-actual-depth-owner"},
          {"raw_trace", "device_conditional_gpu_trace_ring.u32"},
          {"metadata", "device_conditional_replay.json"},
          {"force_submissions", device_conditional_force_submissions},
          {"gpu_undecided_submissions", device_conditional_gpu_submissions},
        };
      } else if (o.device_conditional_replay_control) {
        contract["device_conditional_replay_control"] = {
          {"enabled", true},
          {"scope", "force-infer oracle for private adaptive replay"},
        };
      }
      const auto &provenance = *est.raw_model_provenance;
      contract["raw_model_provenance"] = {
        {"schema", 1u},
        {"model", provenance.depth_model},
        {"depth_model_url", provenance.depth_model_url},
        {"onnx_sha256", provenance.onnx_sha256},
        {"preprocess_profile", provenance.preprocess_profile},
        {"preprocess_source_closure_sha256", provenance.preprocess_source_closure_sha256},
        {"raw_width", est.raw_width},
        {"raw_height", est.raw_height},
      };
      if (convex2x_runtime_provenance) {
        contract["prod_zipdepth_convex2x_diagnostics"] = {
          {"schema", 2u},
          {"sidecar", convex2x_diagnostics_filename},
          {"sidecar_sha256", convex2x_diagnostics_sha256},
          {"frame_count", convex2x_diagnostic_frame_count},
          {"input_file_pattern", "model_input_<frame-id>.f32"},
          {"output_file_pattern", "raw_<frame-id>.f32"},
          {"authority", "single-high-input-output-boundary"},
        };
      }
      if (device_conditional_replay_evidence) {
        auto &composite = contract["composite_runtime_provenance"];
        if (est.composite_depth_runtime_provenance) {
          const auto &runtime = *est.composite_depth_runtime_provenance;
          composite = {
            {"schema", 2u},
            {"runtime", "dav2_zipdepth_convex2x_composite"},
            {"model", runtime.model},
            {"onnx_sha256", runtime.onnx_sha256},
            {"embedded_dav2_onnx_sha256", runtime.embedded_dav2_onnx_sha256},
            {"zipdepth_checkpoint_sha256", runtime.zipdepth_checkpoint_sha256},
            {"guidance_preprocess_source_closure_sha256", runtime.guidance_preprocess_source_closure_sha256},
            {"engine_recipe", runtime.engine_recipe},
            {"engine_artifact", runtime.engine_artifact},
            {"active_engine_manifest", runtime.active_engine_manifest},
          };
        }
        contract["adaptive_conditional"] = {
          {"request_policy_schema", models::gpu_adaptive_transaction_policy_schema},
          {"near_identical_detector_source_closure_sha256",
           models::host_sbs_shader_cache::near_identical_detector_source_closure_sha256},
        };
      }
      const auto &content = est.field_content;
      auto &depth_fields = contract["depth_fields"] = {
        {"contract_schema", depth_contract::final_parallax_contract_schema},
        {"authority", depth_contract::final_parallax_authority},
        {"publication_policy", depth_contract::final_parallax_publication_policy},
        {"reuse_policy", depth_contract::final_parallax_reuse_policy},
        {"invalid_policy", depth_contract::final_parallax_invalid_policy},
        {"current_rgb_policy", depth_contract::final_parallax_current_rgb_policy},
        {"dtype", "float32-le"},
        {"layout", "row-major"},
        {"content", {content.left, content.top, content.right, content.bottom}},
      };
      for (const auto &field : drawn_fields) {
        depth_fields[field.name] = {
          {"file_pattern", std::string {field.name} + "_<frame-id>.f32"},
          {"size", field.size},
          {"meaning", field.meaning},
        };
      }
      depth_fields["v2_state"] = {
        {"file_pattern", "v2_state_<frame-id>.json"},
        {"state_dump_schema", depth_contract::v2_state_dump_schema},
      };
      contract["parallax_v2_live"] = {
        {"producer_source_closure_sha256", depth_contract::shader_source_closure_sha256},
        {"renderer_source_closure_sha256", models::host_sbs_shader_cache::parallax_v2_live_renderer_source_closure_sha256},
        {"contract_schema", depth_contract::contract_schema},
      };
      contract["cuda_graph_captured"] = cuda_graph_captured;
      contract["warp_mask"] = {
        {"file_pattern", "warp_mask_<frame-id>.png"},
        {"red", "finite_boundary_extrapolation"},
        {"green", "letters"},
      };
      contract["warp_mapping"] = {
        {"file_pattern", "warp_map_<frame-id>.f32"},
        {"shape_contract", "warp_map_shape.json"},
        {"format", "R32G32_FLOAT"},
        {"dtype", "float32-le"},
        {"layout", "row-major"},
        {"channels", 2u},
        {"channel_names", nlohmann::ordered_json::array({"source_x", "source_y"})},
        {"live_sample", scene_sample_policy},
      };
      if (!publish_json_atomically(fs::path(o.out) / "contract.json", contract)) {
        BOOST_LOG(error) << "sbs-bench: cannot write contract.json";
        return 8;
      }
    } else {
      if (adaptive_state_frame_count != completed_frame_count) {
        BOOST_LOG(error) << "sbs-bench: adaptive-state trace is incomplete";
        return 8;
      }
      if (o.artifacts == artifact_mode_e::conversion &&
          written != static_cast<int>(completed_frame_count)) {
        BOOST_LOG(error) << "sbs-bench: conversion wrote " << written << " of "
                         << completed_frame_count << " required SBS frames";
        return 8;
      }
      if (!resolved_output_geometry) {
        BOOST_LOG(error) << "sbs-bench: completed without authenticated output geometry";
        return 8;
      }

      // Adaptive-only runs deliberately skip allocating/compositing the packed render target, but
      // they attest the same early-authenticated geometry used by conversion.
      const auto &contract_geometry = *resolved_output_geometry;
      const std::string &input_frame_format =
        discovered_input_frame_format;
      const std::string input_texture_format =
        hdr_source ? "R16G16B16A16_FLOAT" : "B8G8R8A8_UNORM";
      const std::string pipeline_color_space =
        hdr_source ? "linear-scRGB" : "sRGB-SDR";
      const std::string packed_texture_format =
        hdr_source ? "R16G16B16A16_FLOAT" : "B8G8R8A8_UNORM";
      const std::string output_frame_format =
        hdr_source ? "linear-scRGB-f16-raw" : "sRGB-BGRA8-raw";
      const std::string output_transfer = hdr_source ? "linear" : "sRGB";
      const std::string output_row_order = "top-down";

      offline_sbs::wire::whole_clip_resolved_runtime_t resolved_runtime {
        .model = model.name,
        .frame_transport = offline_sbs::raw_frame_transport::name,
        .model_url = model.url,
        .depth_front = sbs_cfg.depth.front,
        .depth_behind = sbs_cfg.depth.behind,
        .depth_width = est.field_width,
        .depth_height = est.field_height,
        .depth_reuse_interval = effective_depth_every,
        .cuda_graph = true,
        .cuda_graph_captured = cuda_graph_captured,
        .input_color_space = pipeline_color_space,
        .input_frame_format = input_frame_format,
        .input_texture_format = input_texture_format,
        .input_transfer = hdr_source ? "linear" : "sRGB",
        .input_primaries = hdr_source ? "scRGB/BT.709" : "sRGB/BT.709",
        .input_reference_white_nits = hdr_source ?
                                        std::optional<double> {80.0} :
                                        std::nullopt,
        .packed_texture_format = packed_texture_format,
        .packed_color_space = pipeline_color_space,
        .packed_transfer = hdr_source ? "linear" : "sRGB",
        .packed_primaries = hdr_source ? "scRGB/BT.709" : "sRGB/BT.709",
        .packed_reference_white_nits = hdr_source ?
                                         std::optional<double> {80.0} :
                                         std::nullopt,
        .output_frame_format = output_frame_format,
        .output_transfer = output_transfer,
        .output_primaries = hdr_source ? "scRGB/BT.709" : "sRGB/BT.709",
        .output_reference_white_nits = hdr_source ?
                                         std::optional<double> {80.0} :
                                         std::nullopt,
        .output_row_order = output_row_order,
        .output_ffmpeg_pixel_format = hdr_source ? "gbrpf32le" : "bgra",
        .configured_max_encode_width = sbs_cfg.max_encode_width,
        .resolved_max_output_width = max_width,
        .output_eye_width = contract_geometry.eye_width,
        .output_eye_height = contract_geometry.eye_height,
        .output_sbs_width = contract_geometry.sbs_width,
        .output_sbs_height = contract_geometry.sbs_height,
        .content_scale_x = contract_geometry.content_scale_x,
        .content_scale_y = contract_geometry.content_scale_y,
      };
      const offline_sbs::wire::whole_clip_adaptive_state_t adaptive_state {
        .transport = offline_sbs::completion_channel_t::name,
        .retained_history = false,
        .schema = sbs_adaptive_state::schema_version,
        .capture = std::string {sbs_adaptive_state::capture},
        .frame_count = adaptive_state_frame_count,
      };
      const offline_sbs::wire::whole_clip_sbs_t sbs_contract {
        .enabled = o.artifacts == artifact_mode_e::conversion,
        .frame_count = static_cast<std::uint64_t>(written),
        .width = sbs_w,
        .height = sbs_h,
        .frame_format = hdr_source ? "rgba16f" : "bgra8",
        .transfer = output_transfer,
        .primaries = hdr_source ? "scRGB/BT.709" : "sRGB/BT.709",
        .reference_white_nits = hdr_source ?
                                   std::optional<double> {80.0} : std::nullopt,
        .row_order = output_row_order,
        .ffmpeg_pixel_format = hdr_source ? "gbrpf32le" : "bgra",
      };
      offline_sbs::wire::observation_timeline_contract_t observation_timeline {
        .schema = models::host_sbs_observation_timeline::schema,
        .timestamp_unit = "monotonic-source-us-plus-one",
        .count = observation_timestamps.size(),
        .sha256 = observation_timeline_sha256,
      };
      try {
        offline_sbs::wire::whole_clip_contract_t whole_clip_contract {
          .observation_timeline = std::move(observation_timeline),
          .artifact_mode = std::string {artifact_mode_name(o.artifacts)},
          .inference_mode = "single-pass-tensorrt",
          .depth_inference_enabled = true,
          .scheduled_depth_update_count = tensorrt_enqueue_count,
          .tensorrt_enqueue_count = tensorrt_enqueue_count,
          .depth_provenance = "video_depth_estimator",
          .pipeline_state_provenance = "video_depth_estimator:depth-health-state",
          .model = model.name,
          .source_frame_count = completed_frame_count,
          .source_width = source_width,
          .source_height = source_height,
          .source_first_sequence = follow_first_sequence,
          .depth_reuse_interval = effective_depth_every,
          .resolved_runtime = std::move(resolved_runtime),
          .adaptive_state = std::move(adaptive_state),
          .sbs = sbs_contract,
        };
        // Serializing validates the contract; the worker receives it in memory.
        (void) offline_sbs::wire::to_json(whole_clip_contract);
        native_output->contract = std::move(whole_clip_contract);
      } catch (const offline_sbs::wire::contract_error &exception) {
        BOOST_LOG(error) << "sbs-bench: invalid whole-clip wire contract: "
                         << exception.what();
        return 8;
      }
    }
    BOOST_LOG(info) << "sbs-bench: wrote " << written << " SBS frames + sbs_perf.json to " << o.out;
    return o.artifacts == artifact_mode_e::adaptive || written > 0 ? 0 : 8;
  }

  int run(int argc, char **argv) {
    opts o;
    if (!parse_opts(argc, argv, o)) {
      return 2;
    }
    return run_core(std::move(o), nullptr);
  }

}  // namespace sbs_bench
