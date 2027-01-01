/**
 * @file src/sbs_bench_subtitle_qualification.h
 * @brief File-fed qualification of the letters one completed picture was drawn with.
 *
 * Letters are cut out of the picture with their mask and laid over the finished scene. So the
 * picture with letters is judged against the same scene drawn without them. A pixel that neither a
 * letter nor the hole behind one can reach must stay as it is, a pixel inside a letter must show
 * the picture's own letter, and a pixel inside a hole what the draw was given to put there. What
 * was taken out of the picture must have been marked by the mask and must stand in both eyes again.
 */
#pragma once

#include "generated/depth_coordinate_v2_contract.h"
#include "host_sbs/eye_field.h"
#include "platform/windows/host_sbs_pipeline.h"
#include "platform/windows/host_sbs_v2_renderer.h"
#include "sbs_bench_readback.h"
#include "video_depth_estimator.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace sbs_bench::subtitle_qualification {
  using Microsoft::WRL::ComPtr;
  namespace host_pass = platf::dxgi::host_sbs_pipeline;

  // ---- The draw ----

  struct evidence_t {
    std::array<std::uint32_t, models::depth_coordinate_v2::text_identity_word_count> identity {};
    models::host_sbs_text_groups::view_t grid;
    /// LetterMap, LetterInk, LetterBehind and LetterShift as the draw had them bound. They belong
    /// to the pass and hold until the next picture's letters are prepared.
    std::array<ID3D11ShaderResourceView *, 4u> letters {};
  };

  namespace detail {
    /** Compares what is bound right before the draw with what the draw was to use. */
    struct observer_t {
      const platf::dxgi::host_sbs_v2_draw_command_t &expected;
      bool matched = false;

      template<std::size_t N>
      static bool bound(ID3D11DeviceContext *context, const UINT slot, const std::array<ID3D11ShaderResourceView *, N> &views) {
        std::array<ID3D11ShaderResourceView *, N> actual {};
        context->PSGetShaderResources(slot, UINT(N), actual.data());
        for (auto *view : actual) {
          if (view) {
            view->Release();
          }
        }
        return actual == views;
      }

      static void observe(void *opaque, ID3D11DeviceContext *context) noexcept {
        namespace eye = models::host_sbs_eye_field;
        auto &self = *static_cast<observer_t *>(opaque);
        const auto &draw = self.expected;
        ComPtr<ID3D11PixelShader> pixel;
        context->PSGetShader(&pixel, nullptr, nullptr);
        ComPtr<ID3D11Buffer> geometry, subtitle;
        context->PSGetConstantBuffers(2u, 1u, &geometry);
        context->PSGetConstantBuffers(3u, 1u, &subtitle);
        const auto field = eye::companions(draw.shader_resources[1]);
        self.matched = pixel.Get() == draw.pixel_shader && geometry.Get() == draw.geometry_constants &&
                       subtitle.Get() == draw.subtitle_constants && field &&
                       bound<3u>(context, 0u, draw.shader_resources) && bound<4u>(context, 8u, draw.letters) &&
                       bound<1u>(context, platf::dxgi::host_sbs_soft_edge_slot, {draw.soft_edges}) &&
                       bound<1u>(context, eye::rows_pixel_slot, {field.rows.Get()}) &&
                       bound<1u>(context, eye::eyes_pixel_slot, {field.eyes.Get()});
      }
    };
  }  // namespace detail

  /** Draws `draw`, the shared pass's command for the qualified target, with this picture's letters. */
  inline bool record(ID3D11Device *device, ID3D11DeviceContext *context, host_pass::pass_t &pass,
                     platf::dxgi::host_sbs_v2_draw_command_t draw, const models::depth_observation_views_t &result,
                     const models::host_sbs_subtitle_render_constants_t &constants, evidence_t &evidence,
                     std::string &error) {
    if (!device || !context || !result.completed_frame_valid ||
        !models::parallax_v2_result_is_authenticated(result) || result.input_region.is_video_region() ||
        result.subtitle_work_suppressed) {
      error = "missing authenticated full-source text observation";
      return false;
    }
    evidence.grid = pass.prepare_letters(context, draw, constants, host_pass::subtitle_inputs(result));
    evidence.letters = draw.letters;
    if (!evidence.grid.groups || std::ranges::find(draw.letters, nullptr) != draw.letters.end()) {
      error = "the letters were not prepared";
      return false;
    }
    detail::observer_t observer {draw};
    draw.bound_draw_observer_state = &observer;
    draw.observe_bound_draw = &detail::observer_t::observe;
    if (!platf::dxgi::record_host_sbs_v2_draw(context, draw) || !observer.matched) {
      error = "the draw did not bind this picture's fields and letters";
      return false;
    }
    ComPtr<ID3D11Buffer> staging;
    if (!readback::read_words(device, context, readback::source_of<ID3D11Buffer>(result.text_identity.Get()).Get(),
                              staging, evidence.identity)) {
      error = "the text identity cannot be read";
      return false;
    }
    return true;
  }

  // ---- The picture ----

  /**
   * One SDR picture drawn twice, with letters and without, and what the letters were drawn from.
   *
   * Rows are packed. The three pictures are B8G8R8A8 codes, `behind` is R8G8B8A8, colour times
   * alpha. The analysed picture is the whole source; the mask's rows end with its last one.
   */
  struct picture_t {
    std::uint32_t width = 0u, height = 0u;  ///< of the source
    std::uint32_t packed_width = 0u, packed_height = 0u;  ///< of both eyes side by side
    float content_scale_x = 1.0f, content_scale_y = 1.0f;
    std::span<const std::uint8_t> source, scene, drawn;
    std::span<const float> places;  ///< mapping_ps: the scene's place in the source, x and y per output pixel
    std::span<const std::uint32_t> marks;  ///< the mask: 0 where there is no text
    std::span<const std::uint32_t> map;
    std::span<const std::uint8_t> ink, behind;
    std::span<const float> shifts;  ///< left eye x, y, right eye x, y in source pixels, per text
    bool text_found = false;  ///< the group pass kept a text of the mask
  };

  struct findings_t {
    std::uint32_t texts = 0u;  ///< the highest text number in the map
    std::uint64_t scene_pixels = 0u;  ///< out of reach of every letter and hole
    std::uint64_t letter_pixels = 0u;  ///< wholly letter
    std::uint64_t behind_pixels = 0u;  ///< wholly what stands behind letters
    float letter_error = 0.0f;  ///< largest difference from the picture's own letter, in codes
    float behind_error = 0.0f;  ///< largest difference from what the draw was given, in codes
  };

  /** What a linear sample of 8-bit values may differ by between the card and here. */
  inline constexpr float largest_colour_error = 3.0f;

  namespace detail {
    /** Texels of a `width` x `height` picture around a place given in texels. */
    struct around_t {
      /** Covers the card's rounding of a place and of its blend. */
      static constexpr float margin = 1.0f / 64.0f;

      std::size_t width, height;
      float x, y;

      /** Smallest and largest value a linear footprint extended by `beside` texels can touch. */
      std::array<std::uint8_t, 2> reach(const std::span<const std::uint8_t> values, const std::size_t stride,
                                       const std::size_t channel, const float beside = margin) const {
        const auto [left, right] = range(x, beside, width);
        const auto [top, bottom] = range(y, beside, height);
        std::array<std::uint8_t, 2> found {255u, 0u};
        for (auto row = top; row <= bottom; ++row) {
          for (auto column = left; column <= right; ++column) {
            const auto value = values[(row * width + column) * stride + channel];
            found = {std::min(found[0], value), std::max(found[1], value)};
          }
        }
        return found;
      }

      float sample(const std::span<const std::uint8_t> values, const std::size_t channel) const {
        const auto [left, right] = range(x, 0.0f, width);
        const auto [top, bottom] = range(y, 0.0f, height);
        const auto value = [&](const std::size_t row, const std::size_t column) {
          return float(values[(row * width + column) * 4u + channel]);
        };
        const float across = x - 0.5f - std::floor(x - 0.5f), down = y - 0.5f - std::floor(y - 0.5f);
        return std::lerp(std::lerp(value(top, left), value(top, right), across),
                         std::lerp(value(bottom, left), value(bottom, right), across), down);
      }

    private:
      static std::array<std::size_t, 2> range(const float place, const float beside, const std::size_t count) {
        const auto inside = [count](const float texel) {
          return std::size_t(std::clamp(texel, 0.0f, float(count - 1u)));
        };
        return {inside(std::floor(place - 0.5f - beside)), inside(std::floor(place - 0.5f + beside) + 1.0f)};
      }
    };

    // A hole just outside the linear sample can veto cubic reconstruction in the draw with
    // letters. Check only differing pixels. Use the recorded source places of the same fine
    // derivative quad, without estimating the warp or reconstructing the cubic colour here.
    inline bool hole_can_change_filter(const picture_t &picture, const around_t &place, std::uint32_t px, std::uint32_t py) {
      const float cell_x = std::floor(place.x - 0.5f), cell_y = std::floor(place.y - 0.5f);
      if (cell_x < 1.0f || cell_y < 1.0f || cell_x + 2.0f >= float(place.width) || cell_y + 2.0f >= float(place.height) ||
          (place.x == cell_x + 0.5f && place.y == cell_y + 0.5f) || !place.reach(picture.behind, 4u, 3u, 1.0f)[1]) {
        return false;
      }

      const auto other_x = px ^ 1u, other_y = py ^ 1u, eye_width = picture.packed_width / 2u;
      const float columns = float(eye_width) * picture.content_scale_x;
      const float rows = float(picture.packed_height) * picture.content_scale_y;
      if (!eye_width || other_x >= picture.packed_width || other_y >= picture.packed_height ||
          other_x / eye_width != px / eye_width ||
          std::abs(2.0f * float(other_x % eye_width) + 1.0f - float(eye_width)) > columns ||
          std::abs(2.0f * float(other_y) + 1.0f - float(picture.packed_height)) > rows) {
        return false;
      }
      const auto output = std::size_t(py) * picture.packed_width + px;
      float footprint = 0.0f, displacement = 0.0f;
      const auto measure = [&](std::uint32_t x, std::uint32_t y) {
        const auto peer = std::size_t(y) * picture.packed_width + x;
        const float du = picture.places[2u * peer] - picture.places[2u * output];
        const float dv = picture.places[2u * peer + 1u] - picture.places[2u * output + 1u];
        const float sx = du * float(place.width), sy = dv * float(place.height);
        const float dx = du * columns - (float(x) - float(px)), dy = dv * rows - (float(y) - float(py));
        footprint += sx * sx + sy * sy;
        displacement += dx * dx + dy * dy;
      };
      measure(other_x, py);
      measure(px, other_y);
      if (footprint >= 2.0f || displacement > 0.5f || picture.drawn[4u * output + 3u] != picture.scene[4u * output + 3u]) {
        return false;
      }

      // Both colours stay within the central four texels. A common soft-edge blend can only
      // reduce their difference. A constant channel in particular must be byte-identical.
      for (std::size_t channel = 0u; channel < 3u; ++channel) {
        const auto [low, high] = place.reach(picture.source, 4u, channel, 0.0f);
        const auto index = 4u * output + channel;
        const int change = int(picture.drawn[index]) - int(picture.scene[index]);
        const float linear = place.sample(picture.source, channel);
        if (std::abs(change) > high - low || change < linear - high - largest_colour_error ||
            change > linear - low + largest_colour_error) {
          return false;
        }
      }
      return true;
    }
  }  // namespace detail

  /**
   * Judges the drawn picture. False with a reason when a pixel changed that no letter reaches, when
   * letters or what stands behind them have the wrong colour, or when mask and letters disagree.
   */
  inline bool check_picture(const picture_t &picture, findings_t &findings, std::string &error) {
    using detail::around_t;
    findings = {};
    const std::size_t width = picture.width, height = picture.height, pixels = width * height;
    const std::size_t outputs = std::size_t(picture.packed_width) * picture.packed_height;
    const std::uint32_t eye_width = picture.packed_width / 2u;
    // One texel of the map stands for two by two pixels, the left eye above the right one.
    const std::size_t map_width = (width + 1u) / 2u, map_height = (height + 1u) / 2u;
    if (!pixels || !outputs || picture.source.size() != pixels * 4u || picture.ink.size() != pixels ||
        picture.behind.size() != pixels * 4u || picture.map.size() != 2u * map_width * map_height ||
        picture.scene.size() != outputs * 4u || picture.drawn.size() != outputs * 4u ||
        picture.places.size() != outputs * 2u || picture.shifts.size() % 4u != 0u ||
        picture.marks.size() > pixels || picture.marks.size() % width != 0u) {
      error = "the letters' views do not have the picture's size";
      return false;
    }
    constexpr auto finite = [](const float value) {
      return std::isfinite(value);
    };
    if (!std::ranges::all_of(picture.places, finite)) {
      error = "the scene's places are not finite";
      return false;
    }

    // ---- Every number of the map has one way per eye, and a text is in both eyes or in none ----
    std::array<bool, 2> eye_has_text {};
    for (std::size_t texel = 0u; texel < picture.map.size(); ++texel) {
      const std::uint32_t number = picture.map[texel] & 0xffffu;
      if (number) {
        eye_has_text[texel >= picture.map.size() / 2u] = true;
        findings.texts = std::max(findings.texts, number);
      }
    }
    if (findings.texts > picture.shifts.size() / 4u ||
        !std::ranges::all_of(picture.shifts.first(findings.texts * 4u), finite)) {
      error = "the letter map names a text without a place";
      return false;
    }
    if (eye_has_text != std::array {picture.text_found, picture.text_found}) {
      error = picture.text_found ? "a text was found and an eye does not show it" : "letters were drawn without a text";
      return false;
    }
    for (std::size_t text = 0u; text < findings.texts; ++text) {
      if (std::abs(picture.shifts[text * 4u + 1u] - picture.shifts[text * 4u + 3u]) > around_t::margin) {
        error = "a text stands at two heights";
        return false;
      }
    }
    // The number in the map at a place of the picture, 0 without a text.
    const auto number_at = [&](const float x, const float y, const bool right_eye) -> std::uint32_t {
      if (!(x >= 0.0f && y >= 0.0f && x < float(width) && y < float(height))) {
        return 0u;
      }
      const std::size_t row = std::size_t(y / 2.0f) + (right_eye ? map_height : 0u);
      return picture.map[row * map_width + std::size_t(x / 2.0f)] & 0xffffu;
    };

    // ---- What was taken out was marked, and stands in both eyes again ----
    // Marks above and to the left of a pixel, so that a box is four reads.
    std::vector<std::uint32_t> marks_before((width + 1u) * (height + 1u));
    const std::size_t first_marked_row = height - picture.marks.size() / width;
    for (std::size_t y = 0u; y < height; ++y) {
      std::uint32_t row = 0u;
      for (std::size_t x = 0u; x < width; ++x) {
        row += y >= first_marked_row && picture.marks[(y - first_marked_row) * width + x];
        marks_before[(y + 1u) * (width + 1u) + x + 1u] = marks_before[y * (width + 1u) + x + 1u] + row;
      }
    }
    // A letter's soft edge and the hole around it stay well within this many pixels of the marks.
    const std::size_t edge = height / 270u + 3u;
    for (std::size_t y = 0u; y < height; ++y) {
      const std::size_t above = (y > edge ? y - edge : 0u) * (width + 1u), below = std::min(y + edge + 1u, height) * (width + 1u);
      for (std::size_t x = 0u; x < width; ++x) {
        const std::size_t pixel = y * width + x;
        if (!picture.behind[pixel * 4u + 3u]) {
          continue;
        }
        const std::size_t left = x > edge ? x - edge : 0u, right = std::min(x + edge + 1u, width);
        if (marks_before[below + right] + marks_before[above + left] == marks_before[below + left] + marks_before[above + right]) {
          error = "a part of the picture was taken out that the mask does not mark";
          return false;
        }
        if (!picture.ink[pixel]) {
          continue;
        }
        for (const bool right_eye : {false, true}) {
          // A letter that stands beside the picture need not be seen, and one text may hide another.
          bool settled = false;
          for (std::size_t text = 0u; text < findings.texts && !settled; ++text) {
            const auto *way = &picture.shifts[text * 4u + (right_eye ? 2u : 0u)];
            const float at_x = float(x) + 0.5f + way[0], at_y = float(y) + 0.5f + way[1];
            settled = !(at_x >= 0.0f && at_y >= 0.0f && at_x < float(width) && at_y < float(height)) ||
                      number_at(at_x, at_y, right_eye);
          }
          if (!settled) {
            error = "a letter was taken out of the picture and an eye does not show it";
            return false;
          }
        }
      }
    }

    // ---- The pixels ----
    const float scale_x = std::max(picture.content_scale_x, 1.0e-6f), scale_y = std::max(picture.content_scale_y, 1.0e-6f);
    std::uint64_t changed = 0u;
    for (std::uint32_t py = 0u; py < picture.packed_height; ++py) {
      const float y = ((float(py) + 0.5f) / float(picture.packed_height) - 0.5f * (1.0f - scale_y)) / scale_y * float(height);
      for (std::uint32_t px = 0u; px < picture.packed_width; ++px) {
        const std::size_t output = std::size_t(py) * picture.packed_width + px;
        const auto *drawn = &picture.drawn[output * 4u], *scene = &picture.scene[output * 4u];
        const bool right_eye = px >= eye_width;
        const float across = (float(px - (right_eye ? eye_width : 0u)) + 0.5f) / float(eye_width);
        const float x = (across - 0.5f * (1.0f - scale_x)) / scale_x * float(width);

        // Smallest and largest share of letter and of hole this pixel can have. In the bars beside
        // a picture of another shape there is neither.
        std::array<std::uint8_t, 2> cover {}, taken {};
        around_t letter {width, height, 0.0f, 0.0f}, place = letter;
        if (x > 0.0f && y > 0.0f && x < float(width) && y < float(height)) {
          place.x = std::clamp(picture.places[output * 2u], 0.0f, 1.0f) * float(width);
          place.y = std::clamp(picture.places[output * 2u + 1u], 0.0f, 1.0f) * float(height);
          taken = place.reach(picture.behind, 4u, 3u);
          // Near the edge of a map texel the card may read the one beside it.
          std::array<std::uint32_t, 4> numbers {};
          for (std::size_t corner = 0u; corner < numbers.size(); ++corner) {
            numbers[corner] = number_at(x + (corner & 1u ? around_t::margin : -around_t::margin),
                                        y + (corner & 2u ? around_t::margin : -around_t::margin), right_eye);
          }
          cover = {255u, 0u};
          for (std::size_t corner = 0u; corner < numbers.size(); ++corner) {
            const auto number = numbers[corner];
            if (corner && number == numbers[corner - 1u]) {
              continue;
            }
            std::array<std::uint8_t, 2> ink {};
            if (number) {
              const auto *way = &picture.shifts[(number - 1u) * 4u + (right_eye ? 2u : 0u)];
              letter.x = x - way[0];
              letter.y = y - way[1];
              // A letter that the picture's side cuts off ends there.
              const float beyond = std::max({-letter.x, letter.x - float(width), -letter.y, letter.y - float(height)});
              if (beyond < around_t::margin) {
                ink = letter.reach(picture.ink, 1u, 0u);
              }
              if (beyond > -around_t::margin) {
                ink[0] = 0u;
              }
            }
            cover = {std::min(cover[0], ink[0]), std::max(cover[1], ink[1])};
          }
          if (std::ranges::adjacent_find(numbers, std::ranges::not_equal_to {}) != numbers.end()) {
            cover[0] = 0u;  // two texts, or one and none: which letter it is cannot be said
          }
        }

        if (!cover[1] && !taken[1]) {
          const bool different = !std::equal(drawn, drawn + 4u, scene);
          if (different && detail::hole_can_change_filter(picture, place, px, py)) {
            continue;
          }
          ++findings.scene_pixels;
          changed += different;
        } else if (cover[0] == 255u) {
          ++findings.letter_pixels;
          for (std::size_t channel = 0u; channel < 3u; ++channel) {
            findings.letter_error = std::max(findings.letter_error, std::abs(float(drawn[channel]) - letter.sample(picture.source, channel)));
          }
        } else if (!cover[1] && taken[0] == 255u) {
          ++findings.behind_pixels;
          for (std::size_t channel = 0u; channel < 3u; ++channel) {
            findings.behind_error = std::max(findings.behind_error, std::abs(float(drawn[channel]) - place.sample(picture.behind, 2u - channel)));
          }
        }
      }
    }
    if (changed) {
      error = std::to_string(changed) + " pixels changed that no letter reaches";
      return false;
    }
    if (findings.letter_error > largest_colour_error || findings.behind_error > largest_colour_error) {
      error = "letters differ from the picture's own by " + std::to_string(findings.letter_error) +
              " codes, what stands behind them by " + std::to_string(findings.behind_error);
      return false;
    }
    return true;
  }
}  // namespace sbs_bench::subtitle_qualification
