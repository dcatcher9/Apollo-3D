#include "src/sbs_bench_harness.h"
#include "src/sbs_bench_harness_internal.h"
#include "src/sbs_bench_subtitle_qualification.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {
  namespace qualification = sbs_bench::subtitle_qualification;

  sbs_bench::opts evaluation_with(const float front, const float behind) {
    sbs_bench::opts options;
    options.frames = "frames";
    options.out = "out";
    options.observation_timeline = "observation.timeline";
    options.depth = {front, behind};
    return options;
  }

  TEST(SbsBenchOptionsTest, UsesTheDefaultDepthUnlessOneIsGiven) {
    EXPECT_EQ(sbs_bench::opts {}.depth, stereo_depth::setting_t {});
    const auto accepts = [](const float front, const float behind) {
      return sbs_bench::validate_opts(evaluation_with(front, behind));
    };
    EXPECT_TRUE(accepts(5.0f, 0.0f));
    EXPECT_TRUE(accepts(0.0f, 0.0f));
    EXPECT_TRUE(accepts(12.0f, 0.0f));
    EXPECT_TRUE(accepts(8.9f, 3.1f));
    EXPECT_FALSE(accepts(9.0f, 3.1f));
    EXPECT_FALSE(accepts(0.0f, 3.2f));
    EXPECT_FALSE(accepts(12.1f, 0.0f));
    EXPECT_FALSE(accepts(-0.1f, 0.0f));
    EXPECT_FALSE(accepts(5.0f, -0.1f));
    EXPECT_FALSE(accepts(std::numeric_limits<float>::quiet_NaN(), 0.0f));
  }

  TEST(SbsBenchOptionsTest, NeedsTheTimeOfEveryPicture) {
    auto options = evaluation_with(5.0f, 0.0f);
    options.observation_timeline.clear();
    EXPECT_FALSE(sbs_bench::validate_opts(options));
  }

  TEST(SbsBenchOptionsTest, KeepsPrivateRunsApartFromTheQualification) {
    auto options = evaluation_with(5.0f, 0.0f);
    options.text_groups = true;
    EXPECT_FALSE(sbs_bench::validate_opts(options));
    options.text_mask_qualification = true;
    EXPECT_TRUE(sbs_bench::validate_opts(options));
    options.device_conditional_replay = true;
    EXPECT_FALSE(sbs_bench::validate_opts(options));
    options.text_mask_qualification = options.text_groups = false;
    EXPECT_TRUE(sbs_bench::validate_opts(options));
    options.device_conditional_replay_control = true;
    EXPECT_FALSE(sbs_bench::validate_opts(options));
  }

  /**
   * A picture of 24 x 16 pixels with one letter of 4 x 4 from column `left` on, drawn as
   * include/host_sbs_letters.hlsl does it. Every way is a whole number of pixels and the scene
   * stays in place, so each sample is exactly one texel.
   */
  struct lettered_picture_t {
    static constexpr std::uint32_t width = 24u, height = 16u, map_width = width / 2u, map_height = height / 2u;
    std::vector<std::uint8_t> source, scene, drawn, ink, behind;
    std::vector<float> places, shifts {3.0f, 1.0f, -2.0f, 1.0f};
    std::vector<std::uint32_t> marks, map;
    bool text_found = true;

    explicit lettered_picture_t(const int left = 10):
        source(width * height * 4u),
        ink(width * height),
        behind(width * height * 4u),
        marks(width * height),
        map(2u * map_width * map_height) {
      for (int y = 0; y < int(height); ++y) {
        for (int x = 0; x < int(width); ++x) {
          const std::size_t pixel = y * width + x;
          const bool letter = x >= left && x < left + 4 && y >= 5 && y < 9;
          const std::array<std::uint8_t, 4> colour {std::uint8_t(10u * x), std::uint8_t(15u * y), 40u, 255u};
          std::ranges::copy(letter ? std::array<std::uint8_t, 4> {250u, 240u, 230u, 255u} : colour, &source[pixel * 4u]);
          marks[pixel] = letter;
          ink[pixel] = letter ? 255u : 0u;
          if (x >= left - 1 && x < left + 5 && y >= 4 && y < 10) {
            std::ranges::copy(std::array<std::uint8_t, 4> {60u, 70u, 80u, 255u}, &behind[pixel * 4u]);
          }
        }
      }
      for (const std::uint32_t eye : {0u, 1u}) {
        const int way_x = int(shifts[2u * eye]), way_y = int(shifts[2u * eye + 1u]);
        // The letter and one pixel around it, which a linear sample can reach.
        for (int y = 4 + way_y; y < 10 + way_y; ++y) {
          for (int x = std::max(left - 1 + way_x, 0); x < left + 5 + way_x; ++x) {
            map[std::size_t(y / 2) * map_width + std::size_t(x / 2) + eye * map_width * map_height] = (7u << 16u) | 1u;
          }
        }
      }
      draw();
    }

    void draw() {
      places.assign(2u * width * height * 2u, 0.0f);
      scene.assign(2u * width * height * 4u, 0u);
      drawn = scene;
      for (std::uint32_t y = 0u; y < height; ++y) {
        for (std::uint32_t x = 0u; x < 2u * width; ++x) {
          const std::uint32_t eye = x / width, column = x % width;
          const std::size_t output = y * 2u * width + x, pixel = y * width + column;
          places[output * 2u] = (float(column) + 0.5f) / float(width);
          places[output * 2u + 1u] = (float(y) + 0.5f) / float(height);
          std::copy_n(&source[pixel * 4u], 4u, &scene[output * 4u]);
          std::copy_n(&source[pixel * 4u], 4u, &drawn[output * 4u]);
          if (behind[pixel * 4u + 3u]) {
            for (const std::size_t channel : {0u, 1u, 2u}) {
              drawn[output * 4u + channel] = behind[pixel * 4u + 2u - channel];
            }
          }
          const auto number = map[(y / 2u + eye * map_height) * map_width + column / 2u] & 0xffffu;
          const int from_x = int(column) - int(shifts[2u * eye]), from_y = int(y) - int(shifts[2u * eye + 1u]);
          if (number && from_x >= 0 && from_x < int(width) && from_y >= 0 && from_y < int(height)) {
            const std::size_t from = std::size_t(from_y) * width + std::size_t(from_x);
            if (ink[from]) {
              std::copy_n(&source[from * 4u], 3u, &drawn[output * 4u]);
            }
          }
        }
      }
    }

    bool accepted(qualification::findings_t &findings, std::string &error) const {
      return qualification::check_picture({
        .width = width,
        .height = height,
        .packed_width = 2u * width,
        .packed_height = height,
        .source = source,
        .scene = scene,
        .drawn = drawn,
        .places = places,
        .marks = marks,
        .map = map,
        .ink = ink,
        .behind = behind,
        .shifts = shifts,
        .text_found = text_found,
      }, findings, error);
    }

    /** Why the picture is refused, empty when it is accepted. */
    std::string complaint() const {
      qualification::findings_t findings;
      std::string error;
      return accepted(findings, error) ? std::string {} : error;
    }
  };

  TEST(SbsBenchLettersTest, AcceptsLettersLaidOverAnUntouchedScene) {
    const lettered_picture_t picture;
    qualification::findings_t findings;
    std::string error;
    ASSERT_TRUE(picture.accepted(findings, error)) << error;
    EXPECT_EQ(findings.texts, 1u);
    // Pixels whose neighbours are of the same kind: 2 x 2 of the letter in each eye.
    EXPECT_EQ(findings.letter_pixels, 8u);
    EXPECT_GT(findings.behind_pixels, 0u);
    EXPECT_GT(findings.scene_pixels, 300u);
    EXPECT_EQ(findings.letter_error, 0.0f);
    EXPECT_EQ(findings.behind_error, 0.0f);
  }

  TEST(SbsBenchLettersTest, AcceptsAPictureWithoutText) {
    lettered_picture_t picture;
    picture.text_found = false;
    std::ranges::fill(picture.map, 0u);
    std::ranges::fill(picture.ink, std::uint8_t {0u});
    std::ranges::fill(picture.behind, std::uint8_t {0u});
    picture.draw();
    qualification::findings_t findings;
    std::string error;
    ASSERT_TRUE(picture.accepted(findings, error)) << error;
    EXPECT_EQ(findings.texts, 0u);
    EXPECT_EQ(findings.scene_pixels, 2u * picture.width * picture.height);
  }

  TEST(SbsBenchLettersTest, RefusesAChangedScene) {
    lettered_picture_t picture;
    ++picture.drawn[0];
    EXPECT_NE(picture.complaint().find("no letter reaches"), std::string::npos) << picture.complaint();
  }

  TEST(SbsBenchLettersTest, ARemovedOuterTexelCanChangeOnlyAMagnifiedSceneSample) {
    lettered_picture_t picture;
    constexpr auto width = lettered_picture_t::width, stride = 2u * width;
    constexpr auto pixel = 6u * stride + 7u;
    // The left eye sees the midpoint of columns 7 and 8. Column 9 starts the hole and is
    // the last tap of the wider filter. The two neighbours give a half-texel horizontal
    // step and a one-texel vertical step. Only blue varies along this row.
    picture.places[2u * pixel] = picture.places[2u * (pixel + stride)] = 8.0f / width;
    picture.places[2u * (pixel - 1u)] = 7.5f / width;
    picture.source[4u * (6u * width + 9u)] = 0u;
    picture.scene[4u * pixel] = 80u;
    picture.drawn[4u * pixel] = 75u;
    EXPECT_EQ(picture.complaint(), "");

    const auto rejected = [&] {
      const auto error = picture.complaint();
      EXPECT_NE(error.find("no letter reaches"), std::string::npos) << error;
    };
    --picture.drawn[4u * pixel + 3u];
    rejected();
    ++picture.drawn[4u * pixel + 3u];
    ++picture.drawn[4u * pixel + 2u];
    rejected();
    --picture.drawn[4u * pixel + 2u];
    picture.drawn[4u * pixel] = 30u;
    rejected();
    picture.drawn[4u * pixel] = 75u;
    picture.places[2u * (pixel - 1u)] = 6.75f / width;  // minification
    rejected();
    picture.places[2u * (pixel - 1u)] = 7.875f / width;  // large displacement change
    rejected();

    // One more texel away the same magnification cannot reach the hole.
    picture.places[2u * pixel] = picture.places[2u * (pixel + stride)] = 7.0f / width;
    picture.places[2u * (pixel - 1u)] = 6.5f / width;
    picture.scene[4u * pixel] = 70u;
    picture.drawn[4u * pixel] = 65u;
    rejected();
  }

  TEST(SbsBenchLettersTest, RefusesLettersAndHolesOfTheWrongColour) {
    const auto spoiled = [](const std::uint32_t x, const std::uint32_t y) {
      lettered_picture_t picture;
      picture.drawn[(y * 2u * picture.width + x) * 4u] ^= 0x40u;
      return picture.complaint();
    };
    // The letter's middle in the left eye, and the hole the letter has left there.
    EXPECT_NE(spoiled(14u, 7u).find("letters differ"), std::string::npos) << spoiled(14u, 7u);
    EXPECT_NE(spoiled(10u, 7u).find("what stands behind"), std::string::npos) << spoiled(10u, 7u);
  }

  TEST(SbsBenchLettersTest, EndsALetterThatThePicturesSideCutsOff) {
    lettered_picture_t picture {0};
    EXPECT_EQ(picture.complaint(), "");
    // The left eye sees the letter three pixels further in. Beside it the letter must not go on.
    std::copy_n(&picture.source[7u * picture.width * 4u], 3u, &picture.drawn[(7u * 2u * picture.width + 2u) * 4u]);
    EXPECT_NE(picture.complaint().find("what stands behind"), std::string::npos) << picture.complaint();
  }

  TEST(SbsBenchLettersTest, RefusesATextThatAnEyeDoesNotShow) {
    lettered_picture_t picture;
    std::fill(picture.map.begin() + picture.map.size() / 2u, picture.map.end(), 0u);
    picture.draw();
    EXPECT_NE(picture.complaint().find("an eye does not show it"), std::string::npos) << picture.complaint();

    // A part of the letter is cut off in the right eye only.
    picture = lettered_picture_t {};
    const auto right_eye = picture.map.begin() + picture.map.size() / 2u;
    std::fill(right_eye, right_eye + 4 * picture.map_width, 0u);
    picture.draw();
    EXPECT_NE(picture.complaint().find("a letter was taken out"), std::string::npos) << picture.complaint();
  }

  TEST(SbsBenchLettersTest, RefusesLettersWithoutAMask) {
    lettered_picture_t picture;
    picture.text_found = false;
    EXPECT_NE(picture.complaint().find("without a text"), std::string::npos) << picture.complaint();
    picture.text_found = true;
    std::ranges::fill(picture.marks, 0u);
    EXPECT_NE(picture.complaint().find("does not mark"), std::string::npos) << picture.complaint();
  }

  TEST(SbsBenchLettersTest, RefusesATextWithoutOnePlace) {
    lettered_picture_t picture;
    picture.shifts.clear();
    EXPECT_NE(picture.complaint().find("without a place"), std::string::npos) << picture.complaint();
    picture.shifts = {3.0f, 1.0f, std::numeric_limits<float>::infinity(), 1.0f};
    EXPECT_NE(picture.complaint().find("without a place"), std::string::npos) << picture.complaint();
    picture.shifts = {3.0f, 1.0f, -2.0f, 2.0f};
    EXPECT_NE(picture.complaint().find("two heights"), std::string::npos) << picture.complaint();
  }

  TEST(SbsBenchQualificationTest, RejectsDuplicateSuffixesAndPositionalCollisions) {
    std::string error;
    EXPECT_FALSE(sbs_bench::detail::validate_text_mask_sources({"a_00001.png", "b_00001.png"}, error));
    EXPECT_NE(error.find("duplicate"), std::string::npos);
    // Numeric suffixes sort first. The second file's zero-based fallback is 00001.
    EXPECT_FALSE(sbs_bench::detail::validate_text_mask_sources({"a_00001.png", "still.png"}, error));
    EXPECT_NE(error.find("00001"), std::string::npos);
    EXPECT_TRUE(sbs_bench::detail::validate_text_mask_sources({"a_00000.PNG", "still.png"}, error)) << error;
  }

  TEST(SbsBenchQualificationTest, ChecksEverySelectedExtensionRegardlessOfDirectoryOrder) {
    std::string error;
    EXPECT_FALSE(sbs_bench::detail::validate_text_mask_sources({"a.jpg", "b.png"}, error));
    EXPECT_FALSE(sbs_bench::detail::validate_text_mask_sources({"a.png", "b.JPEG"}, error));
    EXPECT_TRUE(sbs_bench::detail::validate_text_mask_sources({"a.png", "b.PnG"}, error)) << error;
  }

  TEST(SbsBenchGeometryTest, ResolvesOrdinaryPackedGeometry) {
    std::string error;
    const auto geometry = sbs_bench::detail::resolve_sbs_geometry(
      1920, 1080, 8192, error
    );

    ASSERT_TRUE(geometry) << error;
    EXPECT_EQ(geometry->eye_width, 1920u);
    EXPECT_EQ(geometry->eye_height, 1080u);
    EXPECT_EQ(geometry->sbs_width, 3840u);
    EXPECT_EQ(geometry->sbs_height, 1080u);
    EXPECT_FLOAT_EQ(geometry->content_scale_x, 1.0f);
    EXPECT_FLOAT_EQ(geometry->content_scale_y, 1.0f);
  }

  TEST(SbsBenchGeometryTest, AppliesPackedWidthCap) {
    std::string error;
    const auto geometry = sbs_bench::detail::resolve_sbs_geometry(
      3840, 2160, 3840, error
    );

    ASSERT_TRUE(geometry) << error;
    EXPECT_EQ(geometry->eye_width, 1920u);
    EXPECT_EQ(geometry->eye_height, 1080u);
    EXPECT_EQ(geometry->sbs_width, 3840u);
    EXPECT_EQ(geometry->sbs_height, 1080u);
    EXPECT_FLOAT_EQ(geometry->content_scale_x, 1.0f);
    EXPECT_FLOAT_EQ(geometry->content_scale_y, 1.0f);
  }

  TEST(SbsBenchGeometryTest, RejectsPackedWidthBeyondWireBound) {
    std::string error;
    const auto geometry = sbs_bench::detail::resolve_sbs_geometry(
      16384, 16384, std::numeric_limits<int>::max(), error
    );

    EXPECT_FALSE(geometry);
    EXPECT_NE(error.find("32768x16384"), std::string::npos);
    EXPECT_NE(error.find("16384x16384"), std::string::npos);
  }

  TEST(SbsBenchGeometryTest, RejectsInvalidSourceAndCap) {
    std::string error;
    EXPECT_FALSE(sbs_bench::detail::resolve_sbs_geometry(0, 1080, 8192, error));
    EXPECT_FALSE(sbs_bench::detail::resolve_sbs_geometry(16385, 1080, 8192, error));
    EXPECT_FALSE(sbs_bench::detail::resolve_sbs_geometry(1920, 1080, 0, error));
    EXPECT_EQ(error, "source dimensions or output controls are invalid");
  }
}  // namespace
