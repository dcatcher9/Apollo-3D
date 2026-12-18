/**
 * @file src/platform/windows/display_vram_capture.cpp
 * @brief Desktop Duplication and Windows.Graphics.Capture snapshots into Direct3D 11 textures.
 */
// standard includes
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// local includes
#include "display.h"
#include "display_vram_internal.h"
#include "misc.h"
#include "src/config.h"
#include "src/logging.h"
#include "src/video.h"

namespace platf::dxgi {

  bool set_cursor_texture(device_t::pointer device, gpu_cursor_t &cursor, const std::vector<std::uint8_t> &cursor_img, const sbs_cursor::shape_t &shape) {
    // This cursor image may not be used
    if (cursor_img.size() == 0) {
      cursor.input_res.reset();
      cursor.set_texture(0, 0, nullptr);
      return true;
    }

    D3D11_SUBRESOURCE_DATA data {
      cursor_img.data(),
      4 * shape.width,
      0
    };

    // Create texture for cursor
    D3D11_TEXTURE2D_DESC t {};
    t.Width = shape.width;
    t.Height = shape.height;
    t.MipLevels = 1;
    t.ArraySize = 1;
    t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_IMMUTABLE;
    t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    t.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    texture2d_t texture;
    auto status = device->CreateTexture2D(&t, &data, &texture);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to create mouse texture [0x"sv << util::hex(status).to_string_view() << ']';
      return false;
    }

    // Free resources before allocating on the next line.
    cursor.input_res.reset();
    status = device->CreateShaderResourceView(texture.get(), nullptr, &cursor.input_res);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to create cursor shader resource view [0x"sv << util::hex(status).to_string_view() << ']';
      return false;
    }

    cursor.set_texture(t.Width, t.Height, std::move(texture));
    return true;
  }

  void display_ddup_vram_t::add_damage_observer() noexcept {
    damage_observers_.fetch_add(1, std::memory_order_release);
  }

  void display_ddup_vram_t::remove_damage_observer() noexcept {
    damage_observers_.fetch_sub(1, std::memory_order_release);
  }

  static D3D11_BOX ddup_cursor_bounds(const sbs_cursor::snapshot_t &cursor) {
    // The alpha and XOR planes of one decoded shape use the same integer viewport. It is
    // already in capture texture coordinates, including rotation and offscreen placement.
    const auto clip = [](float coordinate, UINT extent) {
      return static_cast<UINT>(std::clamp(coordinate, 0.0f, static_cast<float>(extent)));
    };
    const auto &view = cursor.viewport;
    return {
      clip(view.TopLeftX, cursor.capture_width),
      clip(view.TopLeftY, cursor.capture_height),
      0u,
      clip(view.TopLeftX + view.Width, cursor.capture_width),
      clip(view.TopLeftY + view.Height, cursor.capture_height),
      1u,
    };
  }

  capture_e display_ddup_vram_t::snapshot(const pull_free_image_cb_t &pull_free_image_cb, std::shared_ptr<platf::img_t> &img_out, std::chrono::milliseconds timeout, bool cursor_visible) {
    DXGI_OUTDUPL_FRAME_INFO frame_info {};

    resource_t::pointer res_p {};
    const auto capture_status = dup.next_frame(frame_info, timeout, &res_p);
    resource_t res {res_p};
    if (config::sunshine.diagnostics_enabled) {
      const auto now = std::chrono::steady_clock::now();
      if (acquisition_window_ == std::chrono::steady_clock::time_point {}) {
        acquisition_window_ = now;
      }
      // Count before cursor filtering and before the encoder can replace a
      // queued picture. DXGI counts desktop updates, not game swap-chain calls.
      if (capture_status == capture_e::ok) {
        acquisition_counts_.acquired(frame_info.LastPresentTime.QuadPart != 0, frame_info.AccumulatedFrames,
                                     frame_info.LastMouseUpdateTime.QuadPart != 0 || frame_info.PointerShapeBufferSize > 0);
      } else if (capture_status == capture_e::timeout) {
        ++acquisition_counts_.timed_out;
      }
      if (now - acquisition_window_ >= 20s) {
        const auto seconds = std::chrono::duration<double>(now - acquisition_window_).count();
        BOOST_LOG(info) << "DDup acquisition: seconds="sv << seconds
                        << " pictures="sv << acquisition_counts_.pictures
                        << " accumulated_extra="sv << acquisition_counts_.accumulated_extra
                        << " pointer_only="sv << acquisition_counts_.pointer_only
                        << " timeouts="sv << acquisition_counts_.timed_out;
        acquisition_counts_ = {};
        acquisition_window_ = now;
      }
    }

    const bool record_damage = damage_observers_.load(std::memory_order_acquire) != 0;
    if (!record_damage && damage_history) {
      // Subsequent captures can omit metadata, so the next observer needs a fresh history.
      last_ddup_damage.reset();
      damage_history.reset();
    }
    // Sampled once per acquisition; the encode thread may claim or release the output any time.
    const bool export_owns_output = external_pixels_owner.load(std::memory_order_acquire) != 0;
    // Only an idle source wait re-duplicates. The short pacing probe keeps the duplication.
    if (capture_status == capture_e::timeout && detail::capture_wait_policy_t::waited_for_source(timeout) && dropped_desktop.reduplicate_on_timeout(export_owns_output)) {
      return reduplicate_output();
    }
    if (capture_status != capture_e::ok) {
      return capture_status;
    }

    const bool mouse_update = frame_info.LastMouseUpdateTime.QuadPart != 0 || frame_info.PointerShapeBufferSize > 0;
    const bool desktop_present = frame_info.LastPresentTime.QuadPart != 0;
    const auto acquisition = dropped_desktop.acquire(export_owns_output, desktop_present);
    const bool prior_damage_chain_valid = damage_chain_valid;
    const bool desktop_update = desktop_present ||
                                (res && (acquisition.read_desktop ||
                                         (!prior_damage_chain_valid && !acquisition.skip_pixels)));
    const bool uncertain_desktop = frame_info.ProtectedContentMaskedOut ||
                                   (!desktop_present && (frame_info.AccumulatedFrames || frame_info.TotalMetadataBufferSize || frame_info.RectsCoalesced));
    if (desktop_update || uncertain_desktop) {
      // Retire every pooled copy even if this desktop is subsequently dropped or fails to copy.
      ++desktop_serial_;
    }
    if (!mouse_update && !desktop_update) {
      return capture_e::timeout;
    }
    // A present becomes content after the copy. An uncopied present breaks damage continuity.
    if (desktop_update) {
      damage_chain_valid = false;
    }

    if (frame_info.PointerShapeBufferSize > 0) {
      DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info {};

      util::buffer_t<std::uint8_t> img_data {frame_info.PointerShapeBufferSize};

      UINT dummy;
      const auto status = dup.dup->GetFramePointerShape(img_data.size(), std::begin(img_data), &dummy, &shape_info);
      if (FAILED(status)) {
        BOOST_LOG(error) << "Failed to get new pointer shape [0x"sv << util::hex(status).to_string_view() << ']';

        return capture_e::error;
      }

      auto decoded = dummy <= img_data.size() ?
                       sbs_cursor::decode_shape(shape_info, std::begin(img_data), dummy) : std::nullopt;
      if (!decoded) {
        // A malformed cursor must not interrupt the desktop/game stream or leave the previous
        // pointer shape visible. Empty planes clear both capture textures and the SBS snapshot.
        BOOST_LOG(warning) << "Ignoring invalid Desktop Duplication cursor shape."sv;
        decoded.emplace();
      }
      auto shape = std::make_shared<sbs_cursor::shape_t>(std::move(*decoded));
      if (!set_cursor_texture(device.get(), cursor_alpha, shape->alpha_bgra, *shape) || !set_cursor_texture(device.get(), cursor_xor, shape->xor_bgra, *shape)) {
        return capture_e::error;
      }
      cursor_shape = std::move(shape);
    }

    if (frame_info.LastMouseUpdateTime.QuadPart) {
      cursor_alpha.set_pos(frame_info.PointerPosition.Position.x, frame_info.PointerPosition.Position.y, width, height, display_rotation, frame_info.PointerPosition.Visible);

      cursor_xor.set_pos(frame_info.PointerPosition.Position.x, frame_info.PointerPosition.Position.y, width, height, display_rotation, frame_info.PointerPosition.Visible);
    }

    const bool blend_mouse_cursor = (cursor_alpha.visible || cursor_xor.visible) && cursor_visible;
    const bool skip_pixels = acquisition.skip_pixels || (dropped_desktop.dropped() && !desktop_update);
    const bool redraw_pointer = blend_mouse_cursor || last_pixel_cursor_visible;
    if (!skip_pixels && !desktop_update) {
      // The first acquisition after a display restart can be pointer-only. Use its desktop
      // even for a hidden pointer, without turning mouse time into a content or damage proof.
      // A blank substitute would release the replacement encoder's startup hold.
      if (capture_format == DXGI_FORMAT_UNKNOWN ? !res : !redraw_pointer) {
        img_out.reset();
        return capture_e::timeout;
      }
    }

    texture2d_t src;
    if (desktop_update || !skip_pixels) {
      // A successful DDup acquisition supplies the complete desktop, even on cursor-only
      // updates. Read it while this frame is held and keep content identity independent.
      if (!res) {
        BOOST_LOG(warning) << "Desktop Duplication did not supply the required desktop bitmap."sv;
        return capture_e::reinit;
      }
      const auto status = res->QueryInterface(IID_ID3D11Texture2D, (void **) &src);
      if (FAILED(status)) {
        BOOST_LOG(error) << "Couldn't query interface [0x"sv << util::hex(status).to_string_view() << ']';
        return capture_e::error;
      }

      D3D11_TEXTURE2D_DESC desc {};
      src->GetDesc(&desc);
      // A mode change can race enumeration and invalidate the image pool.
      if (desc.Width != width_before_rotation || desc.Height != height_before_rotation) {
        BOOST_LOG(info) << "Capture size changed ["sv << width << 'x' << height << " -> "sv << desc.Width << 'x' << desc.Height << ']';
        return capture_e::reinit;
      }
      if (capture_format == DXGI_FORMAT_UNKNOWN) {
        capture_format = desc.Format;
        BOOST_LOG(info) << "Capture format ["sv << dxgi_format_to_string(capture_format) << ']';
      }
      if (capture_format != desc.Format) {
        BOOST_LOG(info) << "Capture format changed ["sv << dxgi_format_to_string(capture_format) << " -> "sv << dxgi_format_to_string(desc.Format) << ']';
        return capture_e::reinit;
      }
    }

    sbs_cursor::snapshot_t cursor;
    if (blend_mouse_cursor) {
      cursor = {
        .shape = cursor_shape,
        .viewport = cursor_alpha.texture ? cursor_alpha.cursor_view : cursor_xor.cursor_view,
        .capture_width = static_cast<std::uint32_t>(width_before_rotation),
        .capture_height = static_cast<std::uint32_t>(height_before_rotation),
        .rotation = display_rotation,
        .visible = true,
      };
    }
    // Metadata-only delivery leaves the encoder without a reusable desktop image. Let the first
    // otherwise useful redraw after export restore its pixels even when the cursor is unchanged.
    const bool compare_cursor = skip_pixels || (!desktop_update && redraw_pointer && !last_delivery_skipped_pixels);
    const bool same_cursor = compare_cursor && sbs_cursor::same_presentation(cursor, last_delivered_cursor);
    if (!desktop_update && same_cursor) {
      img_out.reset();
      return capture_e::timeout;
    }

    const auto timestamp_now = std::chrono::steady_clock::now();
    const auto timestamp_qpc = qpc_counter();
    const auto from_qpc = [&](const std::int64_t value) {
      return timestamp_now - qpc_time_difference(timestamp_qpc, value);
    };
    const auto present_timestamp = desktop_present ?
                                     std::optional {from_qpc(frame_info.LastPresentTime.QuadPart)} :
                                     std::nullopt;
    auto frame_timestamp = detail::select_ddup_timestamps(
      present_timestamp,
      frame_info.LastMouseUpdateTime.QuadPart != 0 ?
        std::optional {from_qpc(frame_info.LastMouseUpdateTime.QuadPart)} :
        std::nullopt,
      last_content_timestamp
    ).presentation_timestamp;
    if (desktop_update && !frame_timestamp) {
      frame_timestamp = timestamp_now;
    }

    detail::ddup_damage_update_t damage;
    if (damage_history && !skip_pixels && desktop_present && prior_damage_chain_valid && !acquisition.unknown_damage) {
      damage = dup.damage_update(frame_info, display_rotation, width_before_rotation, height_before_rotation);
      damage.single_desktop_present = detail::ddup_frame_has_one_desktop_present(frame_info);
    }

    if (skip_pixels && desktop_update) {
      last_ddup_damage.reset();
    }
    if (!pull_free_image_cb(img_out)) {
      return capture_e::interrupted;
    }
    auto *image = static_cast<img_d3d_t *>(img_out.get());
    if (skip_pixels) {
      // Export reads only metadata. Keep the cursor in the last real desktop image independent.
      image->ddup_damage.reset();
    } else {
      if (complete_img(image, false)) {
        return capture_e::error;
      }
      const auto &cursor_box = image->ddup_cursor_box;
      const RECT old_cursor {static_cast<LONG>(cursor_box.left), static_cast<LONG>(cursor_box.top),
                             static_cast<LONG>(cursor_box.right), static_cast<LONG>(cursor_box.bottom)};
      const auto copy = detail::plan_ddup_capture_copy(
        image->ddup_desktop_serial, desktop_serial_, image->ddup_damage,
        last_ddup_damage, damage, old_cursor, width_before_rotation, height_before_rotation
      );
      if (copy.kind != detail::ddup_capture_copy_kind_e::none || blend_mouse_cursor) {
        detail::keyed_mutex_lock_t lock {image->capture_mutex.get()};
        if (const auto status = lock.lock(); status != S_OK) {
          BOOST_LOG(error) << "Failed to lock capture texture [0x"sv << util::hex(status).to_string_view() << ']';
          return capture_e::error;
        }
        if (copy.kind == detail::ddup_capture_copy_kind_e::full) {
          device_ctx->CopyResource(image->capture_texture.get(), src.get());
        } else if (copy.kind == detail::ddup_capture_copy_kind_e::region) {
          // The exact retained interval covers every changed desktop pixel. Read one
          // conservative rectangle from the current full bitmap, including this slot's old
          // cursor. Moves need no replay or temporary surface; the source is already current.
          const D3D11_BOX box {static_cast<UINT>(copy.region.left), static_cast<UINT>(copy.region.top), 0u,
                               static_cast<UINT>(copy.region.right), static_cast<UINT>(copy.region.bottom), 1u};
          device_ctx->CopySubresourceRegion(image->capture_texture.get(), 0u, box.left, box.top, 0u, src.get(), 0u, &box);
        }

        if (blend_mouse_cursor) {
          device_ctx->VSSetShader(cursor_vs.get(), nullptr, 0);
          device_ctx->PSSetShader(cursor_ps.get(), nullptr, 0);
          device_ctx->OMSetRenderTargets(1, &image->capture_rt, nullptr);

          if (cursor_alpha.texture) {
            device_ctx->OMSetBlendState(blend_alpha.get(), nullptr, 0xFFFFFFFFu);
            device_ctx->PSSetShaderResources(0, 1, &cursor_alpha.input_res);
            device_ctx->RSSetViewports(1, &cursor_alpha.cursor_view);
            device_ctx->Draw(3, 0);
          }
          if (cursor_xor.texture) {
            device_ctx->OMSetBlendState(blend_invert.get(), nullptr, 0x00FFFFFFu);
            device_ctx->PSSetShaderResources(0, 1, &cursor_xor.input_res);
            device_ctx->RSSetViewports(1, &cursor_xor.cursor_view);
            device_ctx->Draw(3, 0);
          }

          device_ctx->OMSetBlendState(blend_disable.get(), nullptr, 0xFFFFFFFFu);
          ID3D11RenderTargetView *empty_target = nullptr;
          device_ctx->OMSetRenderTargets(1, &empty_target, nullptr);
          device_ctx->RSSetViewports(0, nullptr);
          ID3D11ShaderResourceView *empty_srv = nullptr;
          device_ctx->PSSetShaderResources(0, 1, &empty_srv);
        }
      }
      image->ddup_desktop_serial = !uncertain_desktop ? desktop_serial_ : 0;
      image->ddup_cursor_box = cursor.visible ? ddup_cursor_bounds(cursor) : D3D11_BOX {};

      if (desktop_update) {
        last_ddup_damage.reset();
        if (record_damage) {
          if (!damage_history) {
            // This copied desktop is the first baseline. Only later surfaces need interval metadata.
            damage_history = std::make_shared<detail::ddup_damage_history_t>();
          }
          auto snapshot = damage_history->commit(std::move(damage));
          if (snapshot.history && snapshot.token != 0u) {
            last_ddup_damage = std::move(snapshot);
          }
        }
        last_content_timestamp = present_timestamp ? present_timestamp : frame_timestamp;
        damage_chain_valid = true;
        dropped_desktop.copied();
      }
      image->ddup_damage = last_ddup_damage;
      last_pixel_cursor_visible = blend_mouse_cursor;
    }

    image->cursor = cursor;
    image->pixels_skipped = skip_pixels;
    image->conversion_needed = !skip_pixels || !same_cursor;
    image->blank = false;
    image->frame_timestamp = frame_timestamp;
    image->content_timestamp = last_content_timestamp;
    last_delivered_cursor = std::move(cursor);
    last_delivery_skipped_pixels = skip_pixels;
    return capture_e::ok;
  }

  capture_e display_ddup_vram_t::release_snapshot() {
    return dup.release_frame();
  }

  capture_e display_ddup_vram_t::reduplicate_output() {
    BOOST_LOG(info) << "Desktop Duplication: re-duplicating the output to read the desktop a Game 3D export covered."sv;
    ++desktop_serial_;
    // Duplicating resets the detected format. Keep it so the first acquisition still detects a
    // real format change (and reinitializes) instead of delivering a dummy frame.
    const auto format = capture_format;
    if (const auto status = dup.reset(); status != capture_e::ok) {
      return status;
    }
    if (dup.init(this)) {
      return capture_e::reinit;
    }
    capture_format = format;
    return capture_e::timeout;
  }

  int display_ddup_vram_t::init(const ::video::config_t &config, const std::string &display_name) {
    ++desktop_serial_;
    cursor_shape.reset();
    last_content_timestamp.reset();
    last_ddup_damage.reset();
    dropped_desktop = {};
    last_delivered_cursor = {};
    last_delivery_skipped_pixels = false;
    last_pixel_cursor_visible = false;
    damage_history.reset();
    damage_chain_valid = true;
    if (display_base_t::init(config, display_name, capture_backend_e::ddup) || dup.init(this)) {
      return -1;
    }

    D3D11_SAMPLER_DESC sampler_desc {};
    sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler_desc.MinLOD = 0;
    sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;

    auto status = device->CreateSamplerState(&sampler_desc, &sampler_linear);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to create point sampler state [0x"sv << util::hex(status).to_string_view() << ']';
      return -1;
    }

    status = device->CreateVertexShader(cursor_vs_hlsl->GetBufferPointer(), cursor_vs_hlsl->GetBufferSize(), nullptr, &cursor_vs);
    if (status) {
      BOOST_LOG(error) << "Failed to create scene vertex shader [0x"sv << util::hex(status).to_string_view() << ']';
      return -1;
    }

    {
      int32_t rotation_modifier = display_rotation == DXGI_MODE_ROTATION_UNSPECIFIED ? 0 : display_rotation - 1;
      int32_t rotation_data[16 / sizeof(int32_t)] {rotation_modifier};  // aligned to 16-byte
      auto rotation = make_buffer(device.get(), rotation_data);
      if (!rotation) {
        BOOST_LOG(error) << "Failed to create display rotation vertex constant buffer";
        return -1;
      }
      device_ctx->VSSetConstantBuffers(2, 1, &rotation);
    }

    if (config.dynamicRange && is_hdr()) {
      // This shader will normalize scRGB white levels to a user-defined white level
      status = device->CreatePixelShader(cursor_ps_normalize_white_hlsl->GetBufferPointer(), cursor_ps_normalize_white_hlsl->GetBufferSize(), nullptr, &cursor_ps);
      if (status) {
        BOOST_LOG(error) << "Failed to create cursor blending (normalized white) pixel shader [0x"sv << util::hex(status).to_string_view() << ']';
        return -1;
      }

      constexpr float fallback_sdr_white_nits = 203.0f;
      const auto queried_sdr_white_nits = get_sdr_white_nits();
      const float sdr_white_nits =
        queried_sdr_white_nits && *queried_sdr_white_nits > 0.0f ?
          *queried_sdr_white_nits :
          fallback_sdr_white_nits;
      if (!queried_sdr_white_nits || *queried_sdr_white_nits <= 0.0f) {
        BOOST_LOG(warning)
          << "Failed to query the display's SDR reference white; using "sv
          << fallback_sdr_white_nits << " nits for the HDR cursor."sv;
      }

      // scRGB 1.0 represents 80 nits. Cursor texture RGB was decoded from sRGB by the shader.
      float white_multiplier_data[16 / sizeof(float)] {sdr_white_nits / 80.0f};  // aligned to 16-byte
      auto white_multiplier = make_buffer(device.get(), white_multiplier_data);
      if (!white_multiplier) {
        BOOST_LOG(warning) << "Failed to create cursor blending (normalized white) white multiplier constant buffer";
        return -1;
      }

      device_ctx->PSSetConstantBuffers(1, 1, &white_multiplier);
    } else {
      status = device->CreatePixelShader(cursor_ps_hlsl->GetBufferPointer(), cursor_ps_hlsl->GetBufferSize(), nullptr, &cursor_ps);
      if (status) {
        BOOST_LOG(error) << "Failed to create cursor blending pixel shader [0x"sv << util::hex(status).to_string_view() << ']';
        return -1;
      }
    }

    blend_alpha = make_blend(device.get(), true, false);
    blend_invert = make_blend(device.get(), true, true);
    blend_disable = make_blend(device.get(), false, false);

    if (!blend_disable || !blend_alpha || !blend_invert) {
      return -1;
    }

    device_ctx->OMSetBlendState(blend_disable.get(), nullptr, 0xFFFFFFFFu);
    device_ctx->PSSetSamplers(0, 1, &sampler_linear);
    device_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    return 0;
  }

  /**
   * Get the next frame from the Windows.Graphics.Capture API and copy it into a new snapshot texture.
   * @param pull_free_image_cb call this to get a new free image from the video subsystem.
   * @param img_out the captured frame is returned here
   * @param timeout how long to wait for the next frame
   * @param cursor_visible
   */
  capture_e display_wgc_vram_t::snapshot(const pull_free_image_cb_t &pull_free_image_cb, std::shared_ptr<platf::img_t> &img_out, std::chrono::milliseconds timeout, bool cursor_visible) {
    texture2d_t src;
    detail::wgc_timestamp_t frame_time {};
    dup.set_cursor_visible(cursor_visible);
    auto capture_status = dup.next_frame(timeout, &src, frame_time);
    // Sampled once per frame; the encode thread may claim or release the output any time.
    const bool export_owns_output = external_pixels_owner.load(std::memory_order_acquire) != 0;
    // A static screen sends no frame once an export releases the output. Copy the newest frame
    // forwarded without pixels meanwhile, which is still the current screen: a timeout means no
    // newer frame is waiting. Unlike a re-duplication this is one cheap copy, so a short pacing
    // probe may make it too, and the desktop returns without waiting for an idle source timeout.
    const bool kept_frame = capture_status == capture_e::timeout && !export_owns_output && dup.kept_frame_texture(&src, frame_time);
    if (capture_status != capture_e::ok && !kept_frame) {
      return capture_status;
    }

    const auto timestamp_now = std::chrono::steady_clock::now();
    const auto frame_timestamp = kept_frame ? timestamp_now :
                                              timestamp_now - detail::wgc_frame_age(
                                                                qpc_counter(),
                                                                qpc_frequency(),
                                                                frame_time
                                                              );
    D3D11_TEXTURE2D_DESC desc {};
    src->GetDesc(&desc);

    // It's possible for our display enumeration to race with mode changes and result in
    // mismatched image pool and desktop texture sizes. If this happens, just reinit again.
    if (desc.Width != width_before_rotation || desc.Height != height_before_rotation) {
      BOOST_LOG(info) << "Capture size changed ["sv << width << 'x' << height << " -> "sv << desc.Width << 'x' << desc.Height << ']';
      return capture_e::reinit;
    }

    // It's also possible for the capture format to change on the fly. If that happens,
    // reinitialize capture to try format detection again and create new images.
    if (capture_format != desc.Format) {
      BOOST_LOG(info) << "Capture format changed ["sv << dxgi_format_to_string(capture_format) << " -> "sv << dxgi_format_to_string(desc.Format) << ']';
      return capture_e::reinit;
    }

    std::shared_ptr<platf::img_t> img;
    if (!pull_free_image_cb(img)) {
      return capture_e::interrupted;
    }

    auto d3d_img = std::static_pointer_cast<img_d3d_t>(img);
    d3d_img->ddup_damage.reset();
    d3d_img->cursor = {};
    d3d_img->blank = false;  // image is always ready for capture
    if (export_owns_output) {
      // A live external export owns the encoded pixels. WGC exposes no cursor metadata, so the
      // frame carries nothing new for that encoder: forward its timestamp without a copy, and
      // keep the frame for the copy once the export releases the output.
      d3d_img->pixels_skipped = true;
      d3d_img->conversion_needed = false;
      dup.keep_frame();
    } else if (complete_img(d3d_img.get(), false) == 0) {
      detail::keyed_mutex_lock_t lock {d3d_img->capture_mutex.get()};
      if (const auto status = lock.lock(); status != S_OK) {
        BOOST_LOG(error) << "Failed to lock capture texture [0x"sv << util::hex(status).to_string_view() << ']';
        return capture_e::error;
      }
      device_ctx->CopyResource(d3d_img->capture_texture.get(), src.get());
      // This copy, or a newer frame's, supersedes any kept frame.
      dup.drop_kept_frame();
    } else {
      return capture_e::error;
    }
    img_out = img;
    if (img_out) {
      img_out->frame_timestamp = frame_timestamp;
      // WGC does not expose a LastPresentTime equivalent that distinguishes desktop content from
      // cursor-only compositor frames. Window-region attribution therefore abstains on WGC.
      img_out->content_timestamp.reset();
    }

    return capture_e::ok;
  }

  capture_e display_wgc_vram_t::release_snapshot() {
    return dup.release_frame();
  }

  int display_wgc_vram_t::init(const ::video::config_t &config, const std::string &display_name) {
    if (display_base_t::init(config, display_name, capture_backend_e::wgc) || dup.init(this, config)) {
      return -1;
    }

    return 0;
  }
}  // namespace platf::dxgi
