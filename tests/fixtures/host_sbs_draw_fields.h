/**
 * @file tests/fixtures/host_sbs_draw_fields.h
 * @brief Fields made by hand for the draw, and a plain CPU search for the places they name.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <vector>

#include <src/depth_coordinate_v2.h>
#include <src/host_sbs/v2_geometry.h>

namespace host_sbs_test {
  /** Both eyes' shifts and the shown rows of one picture, laid out as the producer leaves them. */
  struct draw_fields_t {
    unsigned width = 0u, height = 0u;  ///< cells of the whole field
    std::array<unsigned, 4> content {};  ///< the picture's cells inside it: left, top, right, bottom
    std::vector<float> eyes;  ///< left eye above right eye
    unsigned row_width = 0u, row_height = 0u;
    std::vector<float> rows;
  };

  /**
   * `shift(x, y, eye_sign)` is the wish for the picture's cell x, y; `row(u, v)` the row shown minus
   * the row, both 0..1. Beside a near thing the field falls as slowly as the contract asks, above
   * and below it steps from one row to the next, and the padding around the picture repeats its edge.
   */
  template<class Shift, class Row>
  draw_fields_t make_draw_fields(const unsigned width, const unsigned height, const std::array<unsigned, 4> content, Shift shift, Row row) {
    namespace v2 = models::depth_coordinate_v2;
    const unsigned w = content[2] - content[0], h = content[3] - content[1];
    draw_fields_t fields {width, height, content, std::vector<float>(std::size_t {2u} * width * height), (w + 3u) / 4u, (h + 3u) / 4u, {}};
    for (const int eye_sign : {-1, 1}) {
      std::vector<double> cells(std::size_t {w} * h);
      const auto at = [&](const unsigned x, const unsigned y) -> double & {
        return cells[std::size_t {y} * w + x];
      };
      for (unsigned y = 0u; y < h; ++y) {
        for (unsigned x = 0u; x < w; ++x) {
          at(x, y) = std::clamp<double>(shift(x, y, eye_sign), -v2::shift_limit, v2::shift_limit);
        }
      }
      const double to_right = double(eye_sign > 0 ? v2::seen_slope : v2::covered_slope) / w;
      const double to_left = double(eye_sign > 0 ? v2::covered_slope : v2::seen_slope) / w;
      for (unsigned y = 0u; y < h; ++y) {
        for (unsigned x = 1u; x < w; ++x) {
          at(x, y) = std::max(at(x, y), at(x - 1u, y) - to_right);
        }
        for (unsigned x = w - 1u; x-- > 0u;) {
          at(x, y) = std::max(at(x, y), at(x + 1u, y) - to_left);
        }
      }
      for (unsigned y = 0u; y < height; ++y) {
        for (unsigned x = 0u; x < width; ++x) {
          fields.eyes[(std::size_t {eye_sign > 0 ? height : 0u} + y) * width + x] =
            float(at(std::clamp(x, content[0], content[2] - 1u) - content[0], std::clamp(y, content[1], content[3] - 1u) - content[1]));
        }
      }
    }
    for (unsigned y = 0u; y < fields.row_height; ++y) {
      for (unsigned x = 0u; x < fields.row_width; ++x) {
        fields.rows.push_back(row((4.0f * float(x) + 2.0f) / float(w), (4.0f * float(y) + 2.0f) / float(h)));
      }
    }
    return fields;
  }

  /** The same shift everywhere and every row at its own place. */
  inline draw_fields_t constant_draw_fields(const unsigned width, const unsigned height, const float shift) {
    return make_draw_fields(
      width,
      height,
      {0u, 0u, width, height},
      [=](unsigned, unsigned, int) {
        return shift;
      },
      [](float, float) {
        return 0.0f;
      }
    );
  }

  /** The rows of the fields around an output row: the upper one, and the share of the lower one. */
  struct draw_rows_t {
    std::size_t upper;
    double share;
  };

  inline draw_rows_t find_draw_rows(const draw_fields_t &fields, const models::host_sbs_v2_geometry_t &geometry, const double v) {
    const bool page = geometry.video_roi_active != 0.0f;
    const double top = page ? geometry.video_roi_top : 0.0, down = (page ? geometry.video_roi_bottom : 1.0) - top;
    const double h = fields.content[3] - fields.content[1];
    const double row = std::clamp((v - top) / down * h - 0.5, 0.0, h - 1.0);
    const double upper = std::min(std::floor(row), h - 2.0);
    return {std::size_t(upper) + fields.content[1], row - upper};
  }

  /** How many cells the shift changes at most from the row `upper` to the next one, in both eyes. */
  inline double widest_row_step(const draw_fields_t &fields, const std::size_t upper) {
    double step = 0.0;
    for (const unsigned eye : {0u, fields.height}) {
      for (unsigned x = fields.content[0]; x < fields.content[2]; ++x) {
        const auto index = (eye + upper) * fields.width + x;
        step = std::max(step, std::abs(double(fields.eyes[index + fields.width]) - fields.eyes[index]));
      }
    }
    return step * (fields.content[2] - fields.content[0]);
  }

  struct draw_place_t {
    double u, v;
  };

  inline double draw_smoothstep(double low, double high, double value) {
    const double t = std::clamp((value - low) / (high - low), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
  }

  struct draw_half_row_t {
    double lookup_v, colour_v, weight;
  };

  /** Each half keeps its colour centroid. A large local shift change pulls only the
   * displacement lookup towards the corresponding field row, with that row's weight. */
  inline std::array<draw_half_row_t, 2> draw_half_rows(const draw_fields_t &fields, const models::host_sbs_v2_geometry_t &geometry,
                                                       draw_rows_t rows, double source_u, double v, double pixel_height, int eye_sign) {
    const double w = fields.content[2] - fields.content[0], h = fields.content[3] - fields.content[1];
    const bool page = geometry.video_roi_active != 0.0f;
    const double left = page ? geometry.video_roi_left : 0.0;
    const double across = (page ? geometry.video_roi_right : 1.0) - left;
    const double pitch = (page ? geometry.video_roi_bottom - geometry.video_roi_top : 1.0) / h;
    const double column = std::clamp((source_u - left) * w / across - 0.5, 0.0, w - 1.0);
    const double first = std::min(std::floor(column), w - 2.0);
    const auto index = (rows.upper + (eye_sign > 0 ? fields.height : 0u)) * fields.width + fields.content[0] + std::size_t(first);
    const auto change = [&](std::size_t i) {
      return (double(fields.eyes[i + fields.width]) - fields.eyes[i]) * w;
    };
    const double step = std::abs(std::lerp(change(index), change(index + 1u), column - first));
    constexpr double threshold = models::depth_coordinate_v2::row_step_cells;
    const double separate = draw_smoothstep(threshold, 2.0 * threshold, step);
    std::array<draw_half_row_t, 2> halves;
    for (unsigned i = 0; i < halves.size(); ++i) {
      const double centroid = (i - 0.5) * 0.5 * pixel_height;
      const double lookup = std::lerp(centroid, (i - rows.share) * pitch, separate);
      halves[i] = {v + lookup, v + centroid, std::lerp(0.5, i ? rows.share : 1.0 - rows.share, separate)};
    }
    return halves;
  }

  /** Horizontal shift at a cell after interpolating the two source rows. */
  inline auto draw_cell_shift(const draw_fields_t &fields, const models::host_sbs_v2_geometry_t &geometry, double v, int eye_sign) {
    namespace v2 = models::depth_coordinate_v2;
    const bool page = geometry.video_roi_active != 0.0f;
    const double top = page ? geometry.video_roi_top : 0.0;
    const double y = (v - top) / ((page ? geometry.video_roi_bottom : 1.0) - top);
    const double w = fields.content[2] - fields.content[0], h = fields.content[3] - fields.content[1];
    const auto rows = find_draw_rows(fields, geometry, v);
    const double lost_down = page ? double(v2::vertical_shift_cells) * h / w * std::max({-y, y - 1.0, 0.0}) : 0.0;
    return [=, &fields](const double c) {
      const auto column = std::size_t(std::clamp(double(fields.content[0]) + c, 0.0, fields.width - 1.0));
      const auto left_index = rows.upper * fields.width + column;
      const auto right_index = left_index + std::size_t {fields.height} * fields.width;
      const auto index = eye_sign > 0 ? right_index : left_index;
      const double above = fields.eyes[index], below = fields.eyes[index + fields.width];
      const double value = std::lerp(above, below, rows.share);
      const double lost = page ? double(v2::seen_slope) * std::max({-(c + 0.5), c + 0.5 - w, 0.0}) / w + lost_down : 0.0;
      return std::copysign(std::max(std::abs(value) - lost, 0.0), value);
    };
  }

  /** Project every segment forward to locate occlusions independently of the inverse shader walk. */
  inline std::vector<double> projected_cuts(const draw_fields_t &fields, const models::host_sbs_v2_geometry_t &geometry, double v, int eye_sign) {
    const bool page = geometry.video_roi_active != 0.0f;
    const double left = page ? geometry.video_roi_left : 0.0;
    const double across = (page ? geometry.video_roi_right : 1.0) - left;
    const auto w = fields.content[2] - fields.content[0];
    const auto shift = draw_cell_shift(fields, geometry, v, eye_sign);
    std::vector<double> cuts;
    double previous = 0.5 / w - eye_sign * shift(0.0);
    bool covered = false;
    for (unsigned column = 1; column < w; ++column) {
      const double next = (column + 0.5) / w - eye_sign * shift(column);
      const bool collapsed = std::abs(next - previous) * w <= 1.0e-3;
      if (collapsed && !covered) {
        cuts.push_back(left + previous * across);
      }
      previous = next;
      covered = collapsed;
    }
    return cuts;
  }

  /**
   * The place of the source that one eye shows at `u`, `v`, all 0..1 over the source: the point with
   * out(x) = x - eye_sign * shift(x), found by halving. Linear interpolation of the two
   * projected rows preserves their ordering. Beside a video in a page the shift of the
   * video's edge fades out at the contract's slopes.
   */
  inline draw_place_t find_draw_place(const draw_fields_t &fields, const models::host_sbs_v2_geometry_t &geometry, const double u, const double v, const int eye_sign) {
    namespace v2 = models::depth_coordinate_v2;
    const bool page = geometry.video_roi_active != 0.0f;
    const double left = page ? geometry.video_roi_left : 0.0, top = page ? geometry.video_roi_top : 0.0;
    const double across = (page ? geometry.video_roi_right : 1.0) - left, down = (page ? geometry.video_roi_bottom : 1.0) - top;
    const double w = fields.content[2] - fields.content[0], h = fields.content[3] - fields.content[1];
    const double x = (u - left) / across, y = (v - top) / down;

    const auto cell = draw_cell_shift(fields, geometry, v, eye_sign);
    const auto shift = [&](const double place) {
      const double c = place * w - 0.5, first = std::floor(c);
      return std::lerp(cell(first), cell(first + 1.0), c - first);
    };
    const auto shown_before = [&](const double place) {
      return place - eye_sign * shift(place) < x;
    };
    double low = x - 1.1 * v2::shift_limit, high = x + 1.1 * v2::shift_limit;
    for (int step = 0; step < 50; ++step) {
      const double middle = 0.5 * (low + high);
      (shown_before(middle) ? low : high) = middle;
    }
    const double origin = 0.5 * (low + high);

    double shown_row = y;
    if (!page || (origin >= 0.0 && origin <= 1.0 && y >= 0.0 && y <= 1.0)) {
      const double c = std::clamp(origin, 0.0, 1.0) * w / 4.0 - 0.5, r = std::clamp(y, 0.0, 1.0) * h / 4.0 - 0.5;
      const auto value = [&](const double a, const double b) {
        return double(fields.rows[std::size_t(std::clamp(b, 0.0, fields.row_height - 1.0)) * fields.row_width + std::size_t(std::clamp(a, 0.0, fields.row_width - 1.0))]);
      };
      const double a = std::floor(c), b = std::floor(r);
      shown_row = std::clamp(y + std::lerp(std::lerp(value(a, b), value(a + 1.0, b), c - a), std::lerp(value(a, b + 1.0), value(a + 1.0, b + 1.0), c - a), r - b), 0.0, 1.0);
    }
    return {left + origin * across, top + shown_row * down};
  }
}  // namespace host_sbs_test
