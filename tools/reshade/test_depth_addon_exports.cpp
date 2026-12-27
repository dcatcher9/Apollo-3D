/*
 * Copyright (C) 2021 Patrick Mours
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Sunshine test add-on: depth_addon.cpp's runtime-test exports and its
 * depth-selection snapshot contract, moved from that file. Built only into
 * SunshineSBSTest; they reach its internals through depth_addon_test_access.h.
 */

#ifndef SUNSHINE_SBS_RUNTIME_TEST_ADDON
#error "Built only into the test add-on (SunshineSBSTest)"
#endif
#include "depth_addon_test_access.h"
#include "game3d_frame_record.h"
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <string>
#include "depth_refusal.h"
#include "depth_selection_snapshot_test.h"
#include "game3d_test_depth_events.h"
#include "game3d_controls.h"
#include "streamline_depth_provider.h"

static void require_snapshot(bool value, const char *message)
{
  if (!value) throw std::runtime_error(message);
}

static auto snapshot_test_resources(unsigned count)
{
  std::unordered_map<resource, depth_stencil_resource, resource_hash> resources;
  for (unsigned i = 0; i < count; ++i)
  {
    depth_stencil_resource info;
    info.desc.type = resource_type::texture_2d;
    info.desc.heap = memory_heap::default_;
    info.desc.usage = resource_usage::depth_stencil | resource_usage::copy_source;
    info.desc.texture = { i % 2 ? 1920u : 3840u, i % 2 ? 1080u : 2160u, 1, 1, format::d32_float, 1 };
    info.identity = i + 1;
    info.layout_epoch = i + 3;
    info.last_used_in_frame = 100 - i % 4;
    info.first_used_in_frame = i % 5;
    auto &frame = info.last_frame_stats;
    frame.total = { i * 300 + 6, i + 2, i % 4, i % 3,
      { 0, 0, static_cast<float>(info.desc.texture.width), static_cast<float>(info.desc.texture.height), 0, 1 } };
    frame.copied_viewport = { 16, 8, frame.total.last_viewport.width - 32, frame.total.last_viewport.height - 16, .1f, .9f };
    frame.copied_during_frame = i % 2;
    frame.copy_provenance_ambiguous = i % 3 == 0;
    if (i % 7 == 0) frame.total.last_viewport = {}; // Unknown draw/copy coverage.
    if (i % 5 == 0) frame.copied_viewport = {};
    resources.emplace(resource { 0x1000 + uint64_t(i) * 16 }, std::move(info));
  }
  return resources;
}

static bool same_snapshot_viewport(const viewport &a, const viewport &b)
{
  return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height &&
    a.min_depth == b.min_depth && a.max_depth == b.max_depth;
}

static void check_snapshot_row(const depth_selection_resource &a, const depth_stencil_resource &b)
{
  require_snapshot(a.desc.type == b.desc.type && a.desc.heap == b.desc.heap && a.desc.usage == b.desc.usage &&
    a.desc.flags == b.desc.flags && a.desc.texture.width == b.desc.texture.width && a.desc.texture.height == b.desc.texture.height &&
    a.desc.texture.depth_or_layers == b.desc.texture.depth_or_layers && a.desc.texture.levels == b.desc.texture.levels &&
    a.desc.texture.format == b.desc.texture.format && a.desc.texture.samples == b.desc.texture.samples &&
    a.identity == b.identity && a.layout_epoch == b.layout_epoch && a.last_used_in_frame == b.last_used_in_frame &&
    a.first_used_in_frame == b.first_used_in_frame, "Snapshot changed resource identity, description or frame activity");
  const auto &x = a.last_frame_stats;
  const auto &y = b.last_frame_stats;
  require_snapshot(x.total.vertices == y.total.vertices && x.total.drawcalls == y.total.drawcalls &&
    x.total.drawcalls_indirect == y.total.drawcalls_indirect && x.total.scene_writes == y.total.scene_writes &&
    x.total.has_work() == y.total.has_work() && x.total.work_count() == y.total.work_count() &&
    same_snapshot_viewport(x.total.last_viewport, y.total.last_viewport) && same_snapshot_viewport(x.copied_viewport, y.copied_viewport) &&
    x.copied_during_frame == y.copied_during_frame && x.copy_provenance_ambiguous == y.copy_provenance_ambiguous &&
    x.depth_erased == y.depth_erased && a.prior_work_frame == b.prior_work_frame,
    "Snapshot changed draw, mesh/copy work, viewport, copied-frame or hold-gate flags");
  require_snapshot(effective_capture_region(a) == effective_capture_region(b) &&
    candidate_matches_shape(a, 3840, 2160) == candidate_matches_shape(b, 3840, 2160),
    "Snapshot changed capture region or candidate shape admission");
}

// Candidate shape admission at the add-on's defaults. The expected values were
// recorded from the add-on built before its capture filter knobs were removed,
// not computed by hand; the fixed check must reproduce every row.
struct shape_row
{
  uint32_t width, height, frame_width, frame_height;
  bool expected;
};
static constexpr shape_row shape_rows[] = {
  // Zero sizes.
  { 0, 0, 3840, 2160, true }, { 0, 2160, 3840, 2160, true }, { 3840, 0, 3840, 2160, true }, { 1920, 1080, 0, 0, false },
  // Native, DLSS Quality, Balanced, Performance and Ultra Performance, quarter, too small.
  { 3840, 2160, 3840, 2160, true }, { 2560, 1440, 3840, 2160, true }, { 2227, 1253, 3840, 2160, true },
  { 1920, 1080, 3840, 2160, true }, { 1280, 720, 3840, 2160, true }, { 960, 540, 3840, 2160, true },
  { 640, 360, 3840, 2160, false },
  // Square and skinny shadow targets.
  { 1024, 1024, 3840, 2160, false }, { 2048, 2048, 3840, 2160, false }, { 4096, 4096, 3840, 2160, false },
  { 3840, 128, 3840, 2160, false },
  // Output/source ratios 1.85 and 0.5, exactly and just past.
  { 1920, 1080, 3552, 1998, true }, { 1920, 1080, 3553, 1999, true }, { 2000, 1000, 3700, 1850, true },
  { 1999, 1000, 3700, 1850, true }, { 3840, 2160, 1920, 1080, true }, { 3842, 2160, 1920, 1080, false },
  { 3840, 2162, 1920, 1080, false }, { 1921, 1080, 3840, 2160, true },
  // Aspect delta about 0.099 and 0.101 at both ratio edges.
  { 1096, 584, 1920, 1080, true }, { 1097, 584, 1920, 1080, false }, { 980, 584, 1920, 1080, true },
  { 979, 584, 1920, 1080, false }, { 3626, 2160, 1920, 1080, true }, { 3622, 2160, 1920, 1080, false },
  { 4054, 2160, 1920, 1080, false }, { 4058, 2160, 1920, 1080, false }, { 2192, 1168, 3840, 2160, true },
  { 2194, 1168, 3840, 2160, false }, { 7252, 4320, 3840, 2160, true }, { 7244, 4320, 3840, 2160, false },
  // Aspect delta 0.1, where float and double rounding disagree: only the
  // float similar-aspect term admits the first two.
  { 2472, 1080, 3440, 1440, true }, { 1260, 600, 2000, 1000, true }, { 906, 540, 1280, 720, true },
  // Ultrawide output.
  { 2580, 1080, 3440, 1440, true }, { 2560, 1440, 3440, 1440, false },
};
enum class shape_region : uint8_t { copied, drawn, preserved };
struct shape_region_row
{
  uint32_t width, height;
  shape_region source;
  uint32_t x, y, region_width, region_height;
  bool expected;
};
// Padded allocations against a 3840x2160 frame; the last row's viewport
// exceeds the allocation, so the whole allocation is the region.
static constexpr shape_region_row shape_region_rows[] = {
  { 4096, 4096, shape_region::copied, 0, 0, 2560, 1440, true },
  { 4096, 4096, shape_region::drawn, 0, 0, 1920, 1080, true },
  { 4096, 4096, shape_region::preserved, 0, 0, 1280, 720, true },
  { 2048, 2048, shape_region::copied, 16, 8, 1920, 1080, true },
  { 4096, 4096, shape_region::copied, 0, 0, 1024, 1024, false },
  { 4096, 4096, shape_region::drawn, 0, 0, 5000, 3000, false },
};

static bool shape_admits(const depth_stencil_resource &info, uint32_t frame_width, uint32_t frame_height)
{
  const bool admitted = candidate_matches_shape(info, frame_width, frame_height);
  require_snapshot(admitted == candidate_matches_shape(depth_selection_resource(info), frame_width, frame_height),
    "Snapshot changed candidate shape admission");
  return admitted;
}

static void check_candidate_shape_table()
{
  char message[160];
  for (const auto &row : shape_rows)
  {
    depth_stencil_resource info;
    info.desc.type = resource_type::texture_2d;
    info.desc.texture = { row.width, row.height, 1, 1, format::d32_float, 1 };
    std::snprintf(message, sizeof(message), "Candidate shape admission changed for %ux%u at a %ux%u frame",
      row.width, row.height, row.frame_width, row.frame_height);
    require_snapshot(shape_admits(info, row.frame_width, row.frame_height) == row.expected, message);
  }
  for (const auto &row : shape_region_rows)
  {
    depth_stencil_resource info;
    info.desc.type = resource_type::texture_2d;
    info.desc.texture = { row.width, row.height, 1, 1, format::d32_float, 1 };
    const viewport view { float(row.x), float(row.y), float(row.region_width), float(row.region_height), 0, 1 };
    auto &stats = info.last_frame_stats;
    if (row.source == shape_region::copied)
    {
      stats.copied_during_frame = true;
      stats.copied_viewport = view;
    }
    else if (row.source == shape_region::drawn)
      stats.total.last_viewport = view;
    else
    {
      info.have_preserved_region = true;
      info.preserved_region = { row.x, row.y, row.region_width, row.region_height, info.layout_epoch };
    }
    std::snprintf(message, sizeof(message), "Candidate shape admission changed for a %ux%u region of a %ux%u allocation",
      row.region_width, row.region_height, row.width, row.height);
    require_snapshot(shape_admits(info, 3840, 2160) == row.expected, message);
  }
}

// A buffer that Generic can neither copy nor sample never competes with one
// that it can, whatever its shape.
static void check_unsupported_candidates()
{
  const auto competes = [](uint16_t layers, uint16_t levels, uint16_t samples) {
    depth_stencil_resource info;
    info.desc.type = resource_type::texture_2d;
    info.desc.texture = { 1920, 1080, layers, levels, format::d32_float, samples };
    return candidate_competes(depth_selection_resource(info), 1920, 1080);
  };
  require_snapshot(competes(1, 1, 1), "An ordinary scene depth buffer does not compete");
  require_snapshot(!competes(1, 1, 4), "A multisampled depth buffer competes");
  require_snapshot(!competes(1, 2, 1), "A depth buffer with a mip chain competes");
  require_snapshot(!competes(2, 1, 1), "A depth buffer with two array slices competes");
}

// The capture crop is the largest viewport drawn since the last full depth
// clear, in execution order across merged recordings (docs/reshade-sbs.md,
// Scene-depth selection limits).
static void check_capture_extent()
{
  const viewport full { 0, 0, 3840, 2160, 0, 1 }, three_quarters { 0, 0, 2880, 1620, 0, 1 },
    half { 0, 0, 1920, 1080, 0, 1 }, quarter { 0, 0, 960, 540, 0, 1 }, transfer {};
  const auto same = [](const viewport &a, const viewport &b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
  };
  depth_stencil_frame_stats frame;
  frame.observe_full_clear(); frame.observe_viewport(full); frame.observe_viewport(half);
  require_snapshot(same(frame.total.last_viewport, full), "A smaller later pass narrowed the frame's capture crop");
  frame = {};
  frame.observe_viewport(three_quarters); frame.observe_full_clear(); frame.observe_viewport(transfer);
  require_snapshot(same(frame.total.last_viewport, three_quarters), "A clear or transfer without a later draw changed the capture crop");
  frame.observe_viewport(half); frame.observe_viewport(quarter);
  require_snapshot(same(frame.total.last_viewport, half) && frame.viewport_restarted && !frame.viewport_restart_pending,
    "A larger pass cleared before the scene still widened the scene's capture crop");
  depth_stencil_resource info;
  info.desc.type = resource_type::texture_2d;
  info.desc.texture = { 3840, 2160, 1, 1, format::d32_float, 1 };
  info.last_frame_stats = frame;
  const auto region = effective_capture_region(info);
  require_snapshot(region.x == 0 && region.y == 0 && region.width == 1920 && region.height == 1080,
    "The capture region did not follow the extent drawn after the last full clear");
  depth_stencil_frame_stats upward;
  upward.observe_viewport({ 0, 1080, 1920, -1080, 0, 1 });
  require_snapshot(same(upward.total.last_viewport, half), "A viewport with a negative height did not give the crop it covers");

  const resource target { 1 };
  const auto merged = [&](const std::initializer_list<void (*)(depth_stencil_frame_stats &)> &earlier,
    const std::initializer_list<void (*)(depth_stencil_frame_stats &)> &later) {
    state_tracking queue(true), list(false);
    for (const auto step : earlier) step(queue.stats_per_used_depth_stencil[target]);
    for (const auto step : later) step(list.stats_per_used_depth_stencil[target]);
    queue.merge(list);
    return queue.stats_per_used_depth_stencil[target];
  };
  static constexpr auto draw_full = +[](depth_stencil_frame_stats &s) { s.observe_viewport({ 0, 0, 3840, 2160, 0, 1 }); };
  static constexpr auto draw_half = +[](depth_stencil_frame_stats &s) { s.observe_viewport({ 0, 0, 1920, 1080, 0, 1 }); };
  static constexpr auto clear = +[](depth_stencil_frame_stats &s) { s.observe_full_clear(); };
  require_snapshot(same(merged({ draw_half }, { draw_full }).total.last_viewport, full),
    "Merged recordings without a clear lost the larger extent");
  require_snapshot(same(merged({ draw_full }, { clear, draw_half }).total.last_viewport, half),
    "A later recording's full clear did not erase the earlier extent");
  require_snapshot(same(merged({ draw_full, clear }, { draw_half }).total.last_viewport, half),
    "A pending clear did not restart at the next recording's draws");
  auto trailing = merged({ draw_full }, { draw_half, clear });
  require_snapshot(same(trailing.total.last_viewport, full) && trailing.viewport_restart_pending,
    "A later recording's trailing clear changed the extent or was lost");
  trailing.observe_viewport(quarter);
  require_snapshot(same(trailing.total.last_viewport, quarter), "A merged pending clear did not restart at the next draw");

  // A rect-less depth clear of the sampled plane covers the whole view.
  depth_stencil_frame_stats panel;
  panel.observe_depth_clear(0, true); panel.observe_viewport(full);
  panel.observe_depth_clear(0, true); panel.observe_viewport(quarter);
  require_snapshot(same(panel.total.last_viewport, quarter), "A whole-view depth clear did not restart the capture crop");
  depth_stencil_frame_stats rects;
  rects.observe_viewport(full); rects.observe_depth_clear(1, true); rects.observe_viewport(quarter);
  depth_stencil_frame_stats other_plane;
  other_plane.observe_viewport(full); other_plane.observe_depth_clear(0, false); other_plane.observe_viewport(quarter);
  require_snapshot(same(rects.total.last_viewport, full) && same(other_plane.total.last_viewport, full),
    "A clear limited to rectangles or another plane restarted the capture crop");
}

// Which work gives a depth crop that stands for the whole 3840x2160 image: one
// view of the image's shape at the texture's corner, with nothing drawn past it
// since the last full depth clear (docs/reshade-sbs.md, Scene-depth selection
// limits). The texture may be larger.
struct whole_image_row
{
  struct step { float x, y, width, height; }; // A draw's viewport; all zero is a full depth clear.
  const char *name;
  uint32_t width, height; // The texture.
  std::vector<step> work;
  bool expected;
};
static void check_whole_image_table()
{
  const whole_image_row rows[] = {
    { "a full view", 2560, 1440, { { 0, 0, 2560, 1440 } }, true },
    { "a full view with a guard band", 2560, 1440, { { 0, 0, 2560, 1440 }, { -32, -32, 2624, 1504 } }, true },
    { "a padded texture", 2564, 1444, { { 0, 0, 2562, 1441 } }, true },
    { "a view in a square texture", 4096, 4096, { { 0, 0, 1920, 1080 } }, true },
    { "a dynamic resolution", 3840, 2160, { {}, { 0, 0, 2880, 1620 }, { 0, 0, 1440, 810 } }, true },
    { "a larger pass cleared away", 3840, 2160, { { 0, 0, 3840, 2160 }, {}, { 0, 0, 1920, 1080 } }, true },
    { "a view offset within a pixel", 3840, 2160, { { .5f, .5f, 1920.9f, 1080.9f } }, true },
    { "a pass one pixel wider", 3840, 2160, { { 0, 0, 1920, 1080 }, { 0, 0, 1921, 1079 } }, true },
    { "a view with a negative height", 3840, 2160, { { 0, 1080, 1920, -1080 } }, true },
    { "a view a quarter of the image's size", 3840, 2160, { { 0, 0, 960, 540 } }, true },
    { "a view under a quarter of the image's size", 3840, 2160, { { 0, 0, 640, 360 } }, false },
    { "a view over twice the image's size", 8192, 4608, { { 0, 0, 8192, 4608 } }, false },
    { "an offset tile", 3840, 2160, { { 1920, 0, 1920, 1080 } }, false },
    { "one tile of four", 3840, 2160,
      { { 1920, 1080, 1920, 1080 }, { 0, 1080, 1920, 1080 }, { 1920, 0, 1920, 1080 }, { 0, 0, 1920, 1080 } }, false },
    { "tiles before a trailing clear", 3840, 2160, { { 1920, 0, 1920, 1080 }, { 0, 0, 1920, 1080 }, {} }, false },
    { "tiles after a clear", 3840, 2160, { { 0, 0, 1920, 1080 }, {}, { 0, 1080, 1920, 1080 }, { 0, 0, 1920, 1080 } }, false },
    { "a tile with a negative height", 3840, 2160, { { 0, 2160, 1920, -1080 }, { 0, 0, 1920, 1080 } }, false },
    { "two players side by side", 3840, 2160, { { 1920, 0, 1920, 2160 }, { 0, 0, 1920, 2160 } }, false },
    { "two players stacked", 3840, 2160, { { 0, 1080, 3840, 1080 }, { 0, 0, 3840, 1080 } }, false },
    { "a shadow-atlas tile", 4096, 4096, { { 0, 0, 2048, 2048 } }, false },
    { "a letterboxed view", 2560, 1440, { { 0, 0, 2560, 1071 } }, false },
    { "a smaller but wider pass", 3840, 2160, { { 0, 0, 2600, 700 }, { 0, 0, 1920, 1080 } }, false },
    { "a smaller but taller pass", 3840, 2160, { { 0, 0, 1920, 1080 }, { 0, 0, 700, 1600 } }, false },
    { "a pass two pixels wider", 3840, 2160, { { 0, 0, 1920, 1080 }, { 0, 0, 1922, 1078 } }, false },
  };
  const resource target { 1 };
  for (const auto &row : rows)
    // The frame's work in one recording, and cut into several in every way.
    for (unsigned cuts = 0; cuts < 1u << (row.work.size() - 1); ++cuts)
    {
      state_tracking queue(true), list(false);
      for (size_t i = 0; i < row.work.size(); ++i)
      {
        const auto &step = row.work[i];
        auto &stats = list.stats_per_used_depth_stencil[target];
        if (step.width == 0) stats.observe_full_clear();
        else stats.observe_viewport({ step.x, step.y, step.width, step.height, 0, 1 });
        if (i + 1 == row.work.size() || (cuts >> i & 1)) { queue.merge(list); list.reset(); }
      }
      depth_stencil_resource info;
      info.desc.type = resource_type::texture_2d;
      info.desc.texture = { row.width, row.height, 1, 1, format::d32_float, 1 };
      info.last_frame_stats = queue.stats_per_used_depth_stencil[target];
      const auto region = effective_capture_region(info);
      char message[160];
      std::snprintf(message, sizeof(message), "The depth of %s was %s for the whole image (recordings cut %x)",
        row.name, row.expected ? "not taken" : "taken", cuts);
      require_snapshot(raw_alignment_assumed(region, drawn_beyond(region, info), row.width, row.height, 3840, 2160) == row.expected, message);
    }
}

// A D3D12 render pass that DISCARDs the sampled plane's depth at its end
// leaves the frame's depth undefined until a later clear without rectangles
// or a whole copy writes all of it, also across merged recordings: the
// end-of-frame copy then makes none (docs/reshade-sbs.md, Selecting scene
// depth).
static void check_end_discard()
{
  const resource target { 1 };
  using step_t = void (*)(depth_stencil_frame_stats &, uint64_t);
  static constexpr step_t discard_end = +[](depth_stencil_frame_stats &s, uint64_t p) { s.observe_depth_discard(p, true); };
  static constexpr step_t discard_start = +[](depth_stencil_frame_stats &s, uint64_t p) { s.observe_depth_discard(p); };
  static constexpr step_t clear = +[](depth_stencil_frame_stats &s, uint64_t p) { s.observe_depth_clear(0, true, p); };
  static constexpr step_t rect_clear = +[](depth_stencil_frame_stats &s, uint64_t p) { s.observe_depth_clear(1, true, p); };
  static constexpr step_t whole_copy = +[](depth_stencil_frame_stats &s, uint64_t p) { s.observe_transfer({ 2 }, p, true); };
  static constexpr step_t part_copy = +[](depth_stencil_frame_stats &s, uint64_t p) { s.observe_transfer({ 2 }, p, false); };
  static constexpr step_t draw = +[](depth_stencil_frame_stats &s, uint64_t p) { s.observe_draw(p); };
  // Two recordings of one frame; the later executes after the earlier.
  const auto undefined = [&](std::initializer_list<step_t> earlier, std::initializer_list<step_t> later) {
    state_tracking queue(true), list(false);
    for (const auto step : earlier) step(queue.stats_per_used_depth_stencil[target], queue.position());
    for (const auto step : later) step(list.stats_per_used_depth_stencil[target], list.position());
    queue.merge(list);
    return queue.stats_per_used_depth_stencil[target].ends_undefined();
  };
  require_snapshot(undefined({ clear, draw, discard_end }, {}), "A pass that DISCARDed the depth at its end left defined depth");
  require_snapshot(undefined({ clear, draw }, { discard_end }), "A later recording's DISCARD at a pass end was lost in the merge");
  require_snapshot(undefined({ discard_end }, { draw }) && undefined({ discard_end }, { rect_clear, draw }) &&
    undefined({ discard_end, part_copy }, {}) && undefined({ discard_end }, { discard_start, draw }),
    "Drawing, a rectangle clear, a partial copy or a DISCARD at a pass start wrote the discarded depth again");
  require_snapshot(!undefined({ clear, draw }, {}) && !undefined({ discard_start, draw }, {}),
    "Depth no pass DISCARDed at its end was taken for undefined");
  require_snapshot(!undefined({ discard_end }, { clear, draw }) && !undefined({ discard_end, clear, draw }, {}) &&
    !undefined({ discard_end }, { whole_copy }) && !undefined({ discard_end, whole_copy }, {}),
    "A clear without rectangles or a whole copy after a DISCARD did not write the depth again");
}

// A copy of another same-geometry candidate is not depth of its own: a history
// copy made before the source drew holds older depth, and a copy the source
// still holds is a duplicate. Only a whole copy of a pass the source then
// overwrote (a clear, with or without rectangles, or a DISCARD) keeps the
// destination (docs/reshade-sbs.md, Selecting scene depth).
static void check_transfer_lineage()
{
  const resource scene { 0x1000 }, history { 0x2000 }, msaa { 0x3000 }, small { 0x4000 }, buffer { 0x5000 };
  generic_depth_device_data device;
  const auto track = [&](resource value, uint32_t width, uint32_t height, uint16_t samples) {
    depth_stencil_resource info;
    info.desc.type = resource_type::texture_2d;
    info.desc.texture = { width, height, 1, 1, format::r32_typeless, samples };
    info.identity = value.handle;
    device.depth_stencil_resources.emplace(value, info);
  };
  track(scene, 1920, 1080, 1); track(history, 1920, 1080, 1); track(msaa, 1920, 1080, 4); track(small, 960, 540, 1);
  // rect_clear: a depth clear limited to one (full-view) rectangle; discard: a
  // D3D12 render pass that DISCARDs the depth; boxed: a copy with a source box
  // spanning the source's whole plane (whole_plane_box decides it is full).
  enum class op { draw, clear, rect_clear, discard, copy, boxed, partial };
  const subresource_box whole { 0, 0, 0, 1920, 1080, 1 }, part { 0, 0, 0, 1920, 540, 1 }, offset { 1, 0, 0, 1920, 1080, 1 };
  const auto &scene_desc = device.depth_stencil_resources.at(scene).desc;
  require_snapshot(whole_plane_box(nullptr, scene_desc) && whole_plane_box(&whole, scene_desc) &&
    !whole_plane_box(&part, scene_desc) && !whole_plane_box(&offset, scene_desc),
    "A copy box spanning the source's whole plane was not a full copy, or a partial box was");
  struct step
  {
    op kind;
    resource target, source;
    step(op k, resource t, resource s = {}) : kind(k), target(t), source(s) {}
  };
  // Records the steps into consecutive recordings (one per group) executed in
  // order, as on_execute_primary merges them, then resolves the queue.
  const auto run = [&](const std::initializer_list<std::initializer_list<step>> &groups) {
    state_tracking queue(true);
    for (const auto &group : groups)
    {
      state_tracking list(false);
      for (const auto &s : group)
      {
        auto &stats = list.stats_per_used_depth_stencil[s.target];
        if (s.kind == op::draw) { stats.total.observed_work = true; ++stats.total.drawcalls; stats.observe_draw(list.position()); }
        else if (s.kind == op::clear) { stats.clear_zero = true; stats.observe_depth_clear(0, true, list.position()); }
        else if (s.kind == op::rect_clear) { stats.clear_zero = true; stats.observe_depth_clear(1, true, list.position()); }
        else if (s.kind == op::discard) stats.observe_depth_discard(list.position());
        else
        {
          stats.total.observed_work = true; ++stats.total.scene_writes;
          const bool full = s.kind == op::copy ||
            (s.kind == op::boxed && whole_plane_box(&whole, device.depth_stencil_resources.at(s.source).desc));
          stats.observe_transfer(s.source, list.position(), full);
        }
      }
      queue.merge(list);
    }
    resolve_transfer_lineage(queue, device);
    return queue.stats_per_used_depth_stencil;
  };
  const auto active = [](const auto &stats, resource value) { return stats.count(value) && stats.at(value).total.has_work(); };
  auto frame = run({{{op::copy, history, scene}, {op::clear, scene}, {op::draw, scene}}});
  require_snapshot(!frame.count(history) && active(frame, scene),
    "A history copy made before its source drew stayed current depth, or left its destination touched");
  frame = run({{{op::clear, history}, {op::copy, history, scene}, {op::clear, scene}, {op::draw, scene}}});
  require_snapshot(frame.count(history) && !active(frame, history) && frame.at(history).clear_zero,
    "A history reset (clear, then copy) lost its clear or kept its copy as activity");
  frame = run({{{op::clear, scene}, {op::draw, scene}}, {{op::copy, history, scene}}});
  require_snapshot(!active(frame, history) && active(frame, scene), "A duplicate of depth its source still holds stayed current depth");
  frame = run({{{op::clear, scene}, {op::draw, scene}, {op::copy, history, scene}}, {{op::clear, scene}, {op::draw, scene}}});
  const auto &kept = frame.at(history);
  require_snapshot(active(frame, history) && kept.clear_zero,
    "A whole copy of a pass its source cleared away lost its activity or the source's clear convention");
  // Every overwrite of the source after the copy counts: a clear limited to
  // rectangles too (it restarts no capture crop, but the pass may be gone).
  frame = run({{{op::clear, scene}, {op::draw, scene}, {op::copy, history, scene}}, {{op::rect_clear, scene}, {op::draw, scene}}});
  require_snapshot(active(frame, history) && frame.at(history).clear_zero,
    "A whole copy of a pass its source cleared by a rectangle lost its activity or the source's clear convention");
  // A render pass that DISCARDs the source's depth after the copy (then a reset
  // draw) overwrites the pass as a clear does; it has no clear value of its
  // own, so the destination takes the source's earlier clear convention.
  frame = run({{{op::clear, scene}, {op::draw, scene}, {op::copy, history, scene}}, {{op::discard, scene}, {op::draw, scene}}});
  require_snapshot(active(frame, history) && frame.at(history).clear_zero &&
    frame.at(scene).depth_erased, "A whole copy of a pass its source discarded lost its activity or the source's clear convention");
  // A copy with a box spanning the source's whole plane is a whole copy.
  frame = run({{{op::clear, scene}, {op::draw, scene}, {op::boxed, history, scene}}, {{op::clear, scene}, {op::draw, scene}}});
  require_snapshot(active(frame, history),
    "A boxed whole copy of a pass its source cleared away lost its activity");
  // A history copy before the source's first draw stays older depth, however
  // the source is overwritten later in the frame.
  frame = run({{{op::boxed, history, scene}, {op::discard, scene}, {op::draw, scene}, {op::rect_clear, scene}, {op::draw, scene}}});
  require_snapshot(!frame.count(history) && active(frame, scene),
    "A history copy made before its source drew stayed current depth after a later overwrite");
  frame = run({{{op::clear, scene}, {op::draw, scene}, {op::partial, history, scene}, {op::clear, scene}, {op::draw, scene}}});
  require_snapshot(!active(frame, history), "A partial copy of a pass was preferred over a source that drew");
  frame = run({{{op::copy, history, scene}}});
  require_snapshot(!active(frame, history), "A copy of a source with no work in this queue stayed current depth");
  frame = run({{{op::draw, msaa}, {op::copy, history, msaa}}, {{op::draw, small}, {op::copy, history, small}}});
  require_snapshot(active(frame, history), "A copy from a non-candidate or another geometry lost its activity");
  frame = run({{{op::draw, msaa}, {op::copy, history, scene}, {op::copy, history, buffer}}});
  require_snapshot(active(frame, history), "A later copy from a non-depth source lost its activity");
  frame = run({{{op::copy, history, scene}, {op::draw, history}, {op::draw, scene}}});
  require_snapshot(active(frame, history), "A destination that also drew lost its activity");
}

// The hold gates (docs/reshade-sbs.md, Selecting scene depth): a Present that
// cleared or discarded the anchor's capture set without any of it working, or
// on which a shape-eligible depth-stencil outside the set drew without having
// worked within the selector's activity grace or at the set's own cadence,
// holds nothing. Everything else
// that the held set left untouched, or worked on, may hold.
static void check_hold_gates()
{
  enum class work { none, draw, clear, clear_draw, discard, copy };
  struct source
  {
    uint32_t width, height;
    uint16_t samples;
    std::vector<work> frames; // Frames 1.. in order; none = not used.
  };
  constexpr uint32_t color_width = 1920, color_height = 1080;
  const auto stats_of = [](work kind) {
    depth_stencil_frame_stats stats;
    if (kind == work::draw || kind == work::clear_draw) { stats.total.observed_work = true; ++stats.total.drawcalls; }
    if (kind == work::copy) { stats.total.observed_work = true; ++stats.total.scene_writes; }
    if (kind == work::clear || kind == work::clear_draw) { stats.clear_zero = true; stats.depth_erased = true; }
    if (kind == work::discard) stats.depth_erased = true;
    return stats;
  };
  // Plays every source's frames through on_present's bookkeeping, then
  // judges the last frame with `set` as the capture set and `held` held.
  const auto judge = [&](const std::vector<source> &sources, const std::vector<unsigned> &set, unsigned held = 1) {
    std::unordered_map<resource, depth_stencil_resource, resource_hash> resources;
    uint64_t frames = 0;
    for (unsigned i = 0; i != sources.size(); ++i)
    {
      depth_stencil_resource info;
      info.desc.type = resource_type::texture_2d;
      info.desc.texture = { sources[i].width, sources[i].height, 1, 1, format::d32_float, sources[i].samples };
      info.identity = i + 1;
      for (unsigned frame = 0; frame != sources[i].frames.size(); ++frame)
        if (sources[i].frames[frame] != work::none) info.observe_frame(stats_of(sources[i].frames[frame]), frame + 1);
      frames = std::max<uint64_t>(frames, sources[i].frames.size());
      resources.emplace(resource { 0x1000 + uint64_t(i) * 16 }, info);
    }
    sunshine_depth_capture::capture_set captures;
    for (const unsigned id : set) captures.records[captures.count++].identity = id;
    const auto snapshot = snapshot_depth_selection(resources);
    return judge_hold_gate(snapshot, captures, held, frames, color_width, color_height,
      sunshine_depth::selection_policy {}.active_grace_frames());
  };
  using w = work;
  const source anchor { 1920, 1080, 1, { w::draw, w::draw, w::draw } };
  // Untouched, or worked on: the hold stays open.
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 1920, 1080, 1, { w::draw, w::draw, w::draw } } }, { 1 }) == hold_gate::open,
    "A HUD drawing every Present into its own depth-stencil refused the anchor's hold");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 960, 540, 1, { w::draw, w::draw, w::draw } } }, { 1 }) == hold_gate::open,
    "An every-Present lower-resolution source refused the hold of the frames the anchor skips");
  require_snapshot(judge({ anchor }, { 1 }) == hold_gate::open, "A set that drew (a refused or failed copy, a missing frame) refused its hold");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::clear_draw } } }, { 1 }) == hold_gate::open,
    "A set that cleared and drew refused its hold");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::copy } } }, { 1 }) == hold_gate::open,
    "A set that received its own copy refused its hold");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::none, w::none } }, { 1920, 1080, 1, { w::none, w::draw, w::none } },
    { 1920, 1080, 1, { w::draw, w::draw, w::draw } } }, { 1, 2 }, 2) == hold_gate::open,
    "An alternating set left untouched on a Present with other depth work refused its hold");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::clear } }, { 1920, 1080, 1, { w::none, w::none, w::draw } } }, { 1, 2 }) == hold_gate::open,
    "A set member that cleared while another drew refused the hold");
  // Cleared without any of the set working: a screen without its scene.
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::clear } } }, { 1 }) == hold_gate::cleared,
    "A Present that cleared the anchor and drew nothing held its last scene");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::discard } } }, { 1 }) == hold_gate::cleared,
    "A Present that discarded the anchor's depth and drew nothing held its last scene");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 1920, 1080, 1, { w::none, w::draw, w::clear } } }, { 1, 2 }) == hold_gate::cleared,
    "A cleared alternating set member with nothing drawn left the hold open");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::clear } } }, {}) == hold_gate::cleared,
    "Clearing the held source outside the routed set left the hold open");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::clear } }, { 1920, 1080, 1, { w::draw, w::draw, w::draw } } }, { 1 }) == hold_gate::cleared,
    "An every-Present HUD drawing beside a cleared anchor left the hold open");
  // A scene pass that starts now in another buffer: another camera's depth.
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 1920, 1080, 1, { w::none, w::none, w::draw } } }, { 1 }) == hold_gate::cut,
    "A same-size unqualified scene starting in another allocation held the previous scene");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 1280, 720, 1, { w::none, w::none, w::draw } } }, { 1 }) == hold_gate::cut,
    "A scene starting in another-size allocation held the previous scene");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::draw, w::draw, w::none } },
    { 1920, 1080, 1, { w::draw, w::none, w::none, w::none, w::draw } } }, { 1 }) == hold_gate::cut,
    "A source drawing again after more than the activity grace without work held the previous scene");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::none, w::none, w::none, w::none, w::none, w::none, w::none, w::draw, w::none } },
    { 1920, 1080, 1, { w::none, w::none, w::draw, w::none, w::none, w::none, w::none, w::none, w::none, w::draw } } }, { 1 }) == hold_gate::cut,
    "A set member resuming after a long gap lent that gap as a cadence to a scene starting in another buffer");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 1920, 1080, 1, { w::clear, w::clear, w::draw } } }, { 1 }) == hold_gate::cut,
    "A source that only cleared on the previous frame and now draws held the previous scene");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 1920, 1080, 4, { w::none, w::none, w::draw } } }, { 1 }) == hold_gate::cut,
    "A multisampled scene starting now held the previous scene");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 1024, 1024, 1, { w::none, w::none, w::draw } } }, { 1 }) == hold_gate::open,
    "A buffer of another aspect (a shadow map) refused the hold");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 1920, 1080, 1, { w::none, w::none, w::copy } } }, { 1 }) == hold_gate::open,
    "A copy into another buffer was taken for a scene pass");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 1920, 1080, 1, { w::none, w::none, w::draw } } }, { 1, 2 }) == hold_gate::open,
    "A member of the anchor's own set was taken for a cut");
  require_snapshot(judge({ { 1920, 1080, 1, { w::none, w::draw, w::none, w::none } }, { 1920, 1080, 1, { w::none, w::none, w::draw, w::none } },
    { 1920, 1080, 1, { w::draw, w::none, w::none, w::draw } }, { 960, 540, 1, { w::draw, w::draw, w::draw, w::draw } } }, { 1, 2 }, 2) == hold_gate::open,
    "An unqualified member of an A/B/C rotation on its turn was taken for a cut");
  require_snapshot(judge({ { 1920, 1080, 1, { w::draw, w::draw, w::none } }, { 1920, 1080, 1, { w::none, w::draw, w::draw } } }, { 1 }) == hold_gate::open,
    "A source that also drew on the previous depth frame was taken for a cut");
  // Rotations as long as a capture set holds (A/B, A/B/C, A/B/C/D: periods 2
  // to 4). The member on its turn is no cut, inside the anchor's set or not
  // yet qualified into it (within the activity grace, or at the set's own
  // cadence, A/B/C/D), with the previous member's capture held; a scene
  // starting in another buffer beside the untouched set is one, and so is
  // one in a buffer idle for longer than the grace and not at the set's
  // cadence, or beside a set that stopped and so lends no cadence; the
  // member on its turn clearing without drawing is a screen without its
  // scene.
  const uint64_t grace = sunshine_depth::selection_policy {}.active_grace_frames();
  for (unsigned period = 2; period <= 4; ++period)
  {
    std::vector<source> rotation;
    std::vector<unsigned> members, qualified;
    for (unsigned member = 0; member != period; ++member)
    {
      source turns { 1920, 1080, 1, {} };
      for (unsigned frame = 0; frame != 3 * period; ++frame)
        turns.frames.push_back(frame % period == member ? w::draw : w::none);
      rotation.push_back(turns);
      members.push_back(member + 1);
      if (member + 1 != period) qualified.push_back(member + 1);
    }
    // The last frame is the last member's turn; the member before it showed the held capture.
    require_snapshot(judge(rotation, members, period - 1) == hold_gate::open,
      "A member of the anchor's A/B, A/B/C or A/B/C/D rotation on its turn refused the hold");
    require_snapshot(judge(rotation, qualified, period - 1) == hold_gate::open,
      "An unqualified member of an A/B, A/B/C or A/B/C/D rotation on its turn was taken for a cut");
    auto cut = rotation;
    for (auto &turns : cut) turns.frames.push_back(w::none);
    cut.push_back({ 1920, 1080, 1, std::vector<work>(3 * period, w::none) });
    cut.back().frames.push_back(w::draw);
    require_snapshot(judge(cut, members, period) == hold_gate::cut,
      "A scene starting in another buffer beside an untouched rotation held the rotation's depth");
    const unsigned beyond = static_cast<unsigned>(std::max<uint64_t>(grace, period)) + 1;
    auto idle = rotation;
    idle.push_back({ 1920, 1080, 1, std::vector<work>(3 * period, w::none) });
    idle.back().frames[3 * period - 1 - beyond] = w::draw;
    idle.back().frames.back() = w::draw;
    require_snapshot(judge(idle, members, period - 1) == hold_gate::cut,
      "A scene starting in a buffer idle for longer than the grace and the rotation's cadence held the rotation's depth");
    // No member drew for longer than its cadence: the set lends none.
    auto stopped = rotation;
    stopped.push_back({ 1920, 1080, 1, std::vector<work>(4 * period + 1, w::none) });
    stopped.back().frames[4 * period - 1 - grace] = w::draw;
    stopped.back().frames.back() = w::draw;
    require_snapshot(judge(stopped, members, period) == hold_gate::cut,
      "A stopped rotation lent its cadence to a scene starting in another buffer");
    auto cleared = rotation;
    cleared.back().frames.back() = w::clear;
    require_snapshot(judge(cleared, members, period - 1) == hold_gate::cleared,
      "A rotation member clearing on its turn without drawing held the previous member's depth");
    // A scene starting on the first member's next turn, in a buffer that
    // drew on its previous turn, exactly one cadence before (beyond the
    // grace: A/B/C/D): the member did not draw, so the buffer took its
    // turn, not a free slot. The same beside an unqualified last member,
    // whose own turn (a free slot) still holds (above).
    if (period > grace)
    {
      auto taken = rotation;
      for (auto &turns : taken) turns.frames.push_back(w::none);
      taken.push_back({ 1920, 1080, 1, std::vector<work>(3 * period + 1, w::none) });
      taken.back().frames[2 * period] = w::draw;
      taken.back().frames.back() = w::draw;
      require_snapshot(judge(taken, members, period) == hold_gate::cut,
        "A scene starting on a rotation member's turn in a buffer that drew exactly one cadence before held the rotation's depth");
      require_snapshot(judge(taken, qualified, period - 1) == hold_gate::cut,
        "A scene starting on a member's turn beside an unqualified member, in a buffer that drew one cadence before, held the depth");
    }
  }
  // on_present's bookkeeping: the last earlier frame with work.
  constexpr uint64_t none = std::numeric_limits<uint64_t>::max();
  depth_stencil_resource info;
  info.observe_frame(stats_of(w::draw), 4);
  require_snapshot(info.prior_work_frame == none && info.first_used_in_frame == 4 && info.last_used_in_frame == 4,
    "A first use claimed earlier work");
  info.observe_frame(stats_of(w::clear), 5);
  require_snapshot(info.prior_work_frame == 4, "Work on the previous depth frame was not kept");
  info.observe_frame(stats_of(w::draw), 6);
  require_snapshot(info.prior_work_frame == 4, "A frame with only a clear counted as work");
  info.observe_frame(stats_of(w::draw), 9);
  require_snapshot(info.prior_work_frame == 6 && info.first_used_in_frame == 4, "The last earlier frame with work was not kept");
  depth_stencil_resource cleared;
  cleared.observe_frame(stats_of(w::clear), 2);
  cleared.observe_frame(stats_of(w::draw), 3);
  require_snapshot(cleared.prior_work_frame == none, "A clear-only first use counted as work");
  // The erased mark survives merging recordings into the queue.
  state_tracking queue(true), list(false);
  list.stats_per_used_depth_stencil[resource { 0x1000 }].depth_erased = true;
  queue.merge(list);
  require_snapshot(queue.stats_per_used_depth_stencil[resource { 0x1000 }].depth_erased, "Merging lost a depth clear or discard");
}

// b3cd556c's takeover wiring (deferred item 7a), through the add-on's own
// helpers: a comparison won after its probe visit ended has no tracked backup,
// so the challenger must not take over (a new capture slot counts copies only
// from the next Present: a mono takeover Present), it gets the next probe
// visit, and once that visit tracks its backup it takes over on its Present.
static void check_won_challenger_takeover()
{
  constexpr unsigned w = 32, h = 18;
  const auto gradient = [](float low, float high) {
    std::vector<float> values(w * h);
    for (unsigned y = 0; y < h; ++y)
      for (unsigned x = 0; x < w; ++x)
        values[y * w + x] = low + (high - low) * (float(x) / (w - 1) * .7f + float(y) / (h - 1) * .3f);
    return values;
  };
  auto exponential = gradient(0, 1);
  for (auto &value : exponential) value = std::exp2(-10 + 8 * value);
  const auto narrow_values = gradient(.04f, .052f);
  const auto narrow = sunshine_depth::analyze_depth(narrow_values.data(), narrow_values.size(), w, h);
  const auto broad = sunshine_depth::analyze_depth(exponential.data(), exponential.size(), w, h);
  const auto candidate = [](uint64_t id, uint64_t frame) {
    sunshine_depth::candidate_info info;
    info.id = id; info.width = 1280; info.height = 720; info.viewport_width = 1280; info.viewport_height = 720;
    info.output_width = 1280; info.output_height = 720; info.last_seen_frame = frame; info.draws = 1; info.vertices = 3;
    return info;
  };
  sunshine_depth::selection_policy policy;
  const auto capture = [&](uint64_t id, const sunshine_depth::depth_quality &quality, uint64_t frame) {
    policy.observe(candidate(id, frame));
    policy.sample(id, quality, frame);
  };
  // test_depth_selection's fresh relative wins: the challenger 2 wins its
  // third paired comparison on a Present only the incumbent 1 rendered.
  for (uint64_t frame : {8u, 9u, 10u}) { capture(1, narrow, frame); capture(2, broad, frame); }
  policy.choose_assuming_ready(10, 1);
  for (uint64_t frame : {11u, 12u, 13u}) { capture(2, broad, frame); policy.choose_assuming_ready(frame, 1); }
  capture(1, narrow, 14); policy.choose_assuming_ready(14, 1);
  capture(2, broad, 14); policy.choose_assuming_ready(14, 1);
  capture(1, narrow, 15); policy.choose_assuming_ready(15, 1);
  policy.observe(candidate(2, 15));
  require_snapshot(policy.won_challenger_id() == 2, "The takeover row's challenger did not win its comparison");
  std::unordered_map<resource, depth_stencil_resource, resource_hash> resources;
  for (uint64_t id : {1u, 2u})
  {
    depth_stencil_resource info;
    info.desc.type = resource_type::texture_2d;
    info.desc.texture = { 1280, 720, 1, 1, format::d32_float, 1 };
    info.identity = id;
    resources.emplace(resource { 0x1000 + id * 16 }, info);
  }
  const auto snapshot = snapshot_depth_selection(resources);
  generic_depth_device_data device_data;
  device_data.frame_index = 15;
  auto waiting = policy;
  const auto untracked = choose_generic_source(waiting, device_data, snapshot, 1, true);
  require_snapshot(untracked.id == 1 && std::string(untracked.reason) == "waiting for the won challenger's capture" &&
    waiting.won_challenger_id() == 2, "A won challenger without a tracked backup took over (a mono takeover Present)");
  sunshine_depth_probe::discovery_hint hint;
  require_snapshot(first_probe_choice(waiting, hint, 15) == 2,
    "A comparison won without a probe visit did not get the next visit, which allocates its backup");
  depth_stencil_backup backup;
  backup.depth_stencil = resource { 0x1000 + 2 * 16 };
  device_data.depth_stencil_backups.push_back(backup);
  require_snapshot(choose_generic_source(policy, device_data, snapshot, 1, true).id == 2,
    "A won challenger whose probe visit tracks its backup did not take over on its rendered Present");
}

static void check_created_depth_textures(); // Defined after the device stand-in they need.
static void check_ticket_release();

static void check_depth_snapshot_contract()
{
  check_created_depth_textures();
  check_ticket_release();
  check_candidate_shape_table();
  check_unsupported_candidates();
  check_capture_extent();
  check_whole_image_table();
  check_end_discard();
  check_transfer_lineage();
  check_hold_gates();
  check_won_challenger_takeover();

  // Candidate counters follow the capture-owner count.
  generic_depth_device_data demand_device;
  require_snapshot(!tracking_demand(demand_device).counters,
    "Hidden API-native path retained candidate demand");
  demand_device.generic_capture_users.store(1);
  require_snapshot(tracking_demand(demand_device).counters,
    "Generic/shared preservation lost numeric capture statistics");

  // An already recorded command list may execute after candidate demand
  // stops. Merge preserves transport evidence, never its old counters.
  const resource tracked {0x1000};
  state_tracking cached(false), merged(false);
  auto &cached_stats = cached.stats_per_used_depth_stencil[tracked];
  cached_stats.total = {1200, 12, 3, 2, {0, 0, 1920, 1080, 0, 1}};
  cached_stats.clear_zero = true;
  merged.merge(cached); // Existing detailed accumulation must be cleared too.
  merged.merge(cached, {false});
  const auto &paused = merged.stats_per_used_depth_stencil.at(tracked);
  require_snapshot(paused.total.has_work() && paused.total.work_count() == 0 &&
    paused.total.vertices == 0 && paused.total.drawcalls_indirect == 0,
    "Cached command lists repopulated paused candidate counters");
  require_snapshot(paused.clear_zero &&
    same_snapshot_viewport(paused.total.last_viewport, cached_stats.total.last_viewport),
    "Pausing candidate details changed clear evidence or layout");
  state_tracking resumed(false);
  resumed.merge(merged, {true});
  require_snapshot(resumed.stats_per_used_depth_stencil.at(tracked).total.has_work() &&
    resumed.stats_per_used_depth_stencil.at(tracked).total.work_count() == 0,
    "Resuming counters invented workload for a recording observed while details were paused");
  resumed.merge(cached, {true});
  require_snapshot(resumed.stats_per_used_depth_stencil.at(tracked).total.vertices == 1200 &&
    resumed.stats_per_used_depth_stencil.at(tracked).total.drawcalls == 12,
    "Resumed Generic/shared preservation changed known workload");

  auto resources = snapshot_test_resources(16);
  // Exercise the real capture-layout owner, including transfer/activity-only
  // frames and ambiguous captures. Aggregate rendering does not redefine a copy.
  auto layout = resources.begin()->second;
  layout.last_frame_stats.copied_during_frame = true;
  layout.last_frame_stats.copy_provenance_ambiguous = false;
  layout.last_frame_stats.copied_viewport = {16, 8, 1280, 720, 0, 1};
  observe_preserved_layout(layout, layout.last_frame_stats);
  const auto captured_region = effective_capture_region(layout);
  const auto captured_epoch = layout.layout_epoch;
  layout.last_frame_stats.copied_during_frame = false;
  layout.last_frame_stats.total.last_viewport = {0, 0, 100, 100, 0, 1};
  observe_preserved_layout(layout, layout.last_frame_stats);
  require_snapshot(effective_capture_region(layout) == captured_region && layout.layout_epoch == captured_epoch,
    "Activity-only viewport changed preserved capture layout");
  require_snapshot(effective_capture_region(depth_selection_resource(layout)) == captured_region,
    "Compact source snapshot lost authoritative captured crop");
  layout.last_frame_stats.copied_during_frame = true;
  layout.last_frame_stats.copy_provenance_ambiguous = true;
  layout.last_frame_stats.copied_viewport = {0, 0, 1024, 576, 0, 1};
  observe_preserved_layout(layout, layout.last_frame_stats);
  require_snapshot(effective_capture_region(layout) == captured_region, "Ambiguous copy changed numeric basis");
  layout.last_frame_stats.copy_provenance_ambiguous = false;
  observe_preserved_layout(layout, layout.last_frame_stats);
  require_snapshot(layout.layout_epoch == captured_epoch + 1 && effective_capture_region(layout).width == 1024,
    "A real changed captured viewport did not advance layout identity");
  resources.begin()->second.last_frame_stats.total = {};
  resources.begin()->second.last_used_in_frame = 90; // A live inactive candidate must survive the snapshot.
  const auto legacy = resources; // Exact former on_begin_render_effects copy.
  const auto compact = snapshot_depth_selection(resources);
  require_snapshot(compact.size() == legacy.size(), "Snapshot lost depth resources");
  generic_depth_data old_data, new_data;
  auto old = legacy.begin();
  for (const auto &[resource, info] : compact)
  {
    require_snapshot(old != legacy.end() && old->first == resource, "Snapshot changed workload tie traversal order");
    check_snapshot_row(info, old->second);
    const capture_region retained { 32, 16, 1280, 720, info.layout_epoch };
    old_data.observed_regions[info.identity] = new_data.observed_regions[info.identity] = retained;
    observe_candidate(old_data, old->second, 3840, 2160);
    observe_candidate(new_data, info, 3840, 2160);
    require_snapshot(old_data.observed_regions.at(info.identity) == new_data.observed_regions.at(info.identity),
      "Snapshot changed retained/copy-ambiguous viewport evidence");
    old_data.observed_regions.erase(info.identity); new_data.observed_regions.erase(info.identity);
    observe_candidate(old_data, old->second, 3840, 2160);
    observe_candidate(new_data, info, 3840, 2160);
    require_snapshot(old_data.observed_regions.at(info.identity) == new_data.observed_regions.at(info.identity),
      "Snapshot changed viewport fallback without an earlier observed region");
    ++old;
  }
  require_snapshot(old_data.selection.choose_assuming_ready(100).id == new_data.selection.choose_assuming_ready(100).id,
    "Snapshot changed candidate scoring");
  const auto resource = compact.front().first;
  const auto original = resources.at(resource);
  require_snapshot(find_depth_selection(compact, resource) != compact.end() && !compact.front().second.last_frame_stats.total.has_work(),
    "Snapshot filtered out a live inactive candidate");
  auto recropped = original;
  ++recropped.layout_epoch;
  recropped.last_frame_stats.copied_during_frame = true;
  recropped.last_frame_stats.copy_provenance_ambiguous = false;
  recropped.last_frame_stats.copied_viewport = { 64, 32, 1280, 720, 0, 1 };
  observe_candidate(old_data, recropped, 3840, 2160);
  observe_candidate(new_data, depth_selection_resource(recropped), 3840, 2160);
  require_snapshot(old_data.observed_regions.at(original.identity) == new_data.observed_regions.at(original.identity) &&
    new_data.observed_regions.at(original.identity).x == 64, "Snapshot lost a changed content crop");
  resources.clear();
  for (const auto &[handle, info] : compact)
    check_snapshot_row(info, legacy.at(handle)); // No borrowed rows/history after unlock.
  auto replacement = original;
  replacement.identity += 1000;
  ++replacement.layout_epoch;
  replacement.last_frame_stats.copied_during_frame = true;
  replacement.last_frame_stats.copy_provenance_ambiguous = false;
  replacement.last_frame_stats.copied_viewport = { 64, 32, 1280, 720, 0, 1 };
  resources.emplace(resource, replacement);
  const auto replaced = snapshot_depth_selection(resources);
  const auto fresh = find_depth_selection(replaced, resource);
  require_snapshot(fresh != replaced.end() && fresh->second.identity != compact.front().second.identity &&
    fresh->second.layout_epoch == replacement.layout_epoch && effective_capture_region(fresh->second).x == 64,
    "Native address reuse inherited old snapshot lifetime or crop");

  // Compare the removed live-ID pass + eligible-ID pass with the single final
  // pass. A live inactive candidate is retained; a destroyed and a filtered
  // row are erased before delayed readbacks/selection can see their old evidence.
  const auto quality = sunshine_depth::depth_quality { sunshine_depth::content_kind::useful, 100 };
  generic_depth_data before, after;
  for (uint64_t id : { 1u, 2u, 3u, 9u })
  {
    depth_stencil_resource info = original;
    info.identity = id;
    info.last_frame_stats.total.drawcalls = id == 1 ? 0 : 10;
    info.last_frame_stats.total.scene_writes = 0;
    info.last_used_in_frame = id == 1 ? 90 : 100;
    observe_candidate(before, info, 3840, 2160);
    observe_candidate(after, depth_selection_resource(info), 3840, 2160);
    before.observed_ids.push_back(id); after.observed_ids.push_back(id);
    for (uint64_t frame : { 98u, 99u, 100u })
    {
      before.selection.sample(id, quality, frame);
      after.selection.sample(id, quality, frame);
    }
  }
  const std::vector<uint64_t> live { 1, 2, 3 }, eligible { 1, 2 };
  for (const auto id : before.observed_ids)
    if (std::find(live.begin(), live.end(), id) == live.end())
    {
      before.selection.erase(id); before.observed_regions.erase(id);
    }
  prune_depth_selection(before, eligible);
  prune_depth_selection(after, eligible);
  for (uint64_t id : { 1u, 2u, 3u, 9u })
  {
    const bool retained = id <= 2;
    require_snapshot((after.selection.evidence(id) != nullptr) == retained &&
      after.observed_regions.count(id) == retained &&
      before.observed_regions.count(id) == after.observed_regions.count(id), "Single prune pass changed candidate lifetime");
    after.selection.sample(id, quality, 101);
    require_snapshot((after.selection.evidence(id) != nullptr) == retained, "Late readback resurrected a removed source");
  }
  require_snapshot(after.selection.evidence(1)->confirmed_good,
    "Live inactive candidate lost its retained histogram");
  observe_candidate(after, fresh->second, 3840, 2160);
  require_snapshot(!after.selection.evidence(replacement.identity)->confirmed_good,
    "Recycled resource inherited the prior lifetime's content evidence");
}

template <typename Snapshot>
static uint64_t depth_snapshot_checksum(const Snapshot &snapshot)
{
  uint64_t result = 0;
  for (const auto &[resource, info] : snapshot)
  {
    const auto &stats = info.last_frame_stats;
    result += resource.handle + info.identity * 17 + info.layout_epoch * 31 + info.last_used_in_frame + info.first_used_in_frame +
      info.desc.texture.width + info.desc.texture.height + stats.total.vertices + stats.total.work_count() +
      stats.total.drawcalls_indirect + static_cast<uint64_t>(stats.total.last_viewport.width + stats.total.last_viewport.height) +
      static_cast<uint64_t>(stats.copied_viewport.x + stats.copied_viewport.y + stats.copied_viewport.width + stats.copied_viewport.height) +
      stats.copied_during_frame + stats.copy_provenance_ambiguous;
  }
  return result;
}

template <typename Work>
static double nanoseconds_per(unsigned iterations, Work work)
{
  const auto start = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < iterations; ++i) work();
  const auto stop = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::nano>(stop - start).count() / iterations;
}

extern "C" __declspec(dllexport) BOOL SunshineDepthTestSnapshot(unsigned buffers, unsigned iterations,
  sunshine_depth_snapshot_test_result *output)
{
  if (!output) return FALSE;
  *output = {};
  try
  {
    require_snapshot(buffers <= 512 && iterations && iterations <= 100000, "Invalid benchmark workload");
    check_depth_snapshot_contract();
    const auto resources = snapshot_test_resources(buffers);
    output->deep_value_bytes = buffers * sizeof(decltype(resources)::value_type);
    output->compact_value_bytes = buffers * sizeof(depth_selection_snapshot::value_type);
    const uint64_t expected = depth_snapshot_checksum(resources) * iterations;
    const auto measure = [&](bool deep) {
      uint64_t checksum = 0;
      const double elapsed = nanoseconds_per(iterations, [&] {
        if (deep) { const auto snapshot = resources; checksum += depth_snapshot_checksum(snapshot); }
        else { const auto snapshot = snapshot_depth_selection(resources); checksum += depth_snapshot_checksum(snapshot); }
      });
      require_snapshot(checksum == expected, "Timed snapshots did not produce the same consumed values");
      output->checksum ^= checksum;
      return elapsed;
    };
    measure(true); measure(false); // Warm both allocation paths outside reported rounds.
    for (unsigned round = 0; round < output->rounds; ++round)
    {
      if (round % 2) { output->compact_ns[round] = measure(false); output->deep_ns[round] = measure(true); }
      else { output->deep_ns[round] = measure(true); output->compact_ns[round] = measure(false); }
    }
    output->checksum = expected;
    return TRUE;
  }
  catch (const std::exception &error)
  {
    std::snprintf(output->error, sizeof(output->error), "%s", error.what());
    return FALSE;
  }
}

// Stand-ins for ReShade's device and command list with the functions a draw
// handler calls, which are all in the interfaces' bases, and the device's API.
struct draw_test_device final : api_object
{
  generic_depth_device_data data;
  device_api api = device_api::d3d11;

  uint64_t get_native() const override { return 0; }
  void get_private_data(const uint8_t *, uint64_t *value) const override { *value = reinterpret_cast<uintptr_t>(&data); }
  void set_private_data(const uint8_t *, uint64_t) override {}
  virtual device_api get_api() const { return api; } // Where the device interface has it: first after its base's.
};
struct draw_test_list final : device_object
{
  draw_test_device &owner;
  state_tracking state;

  draw_test_list(draw_test_device &owner, bool immediate) : owner(owner), state(immediate)
  {
    state.current_depth_stencil = { 0x1000 };
    state.current_viewport = { 0, 0, 3840, 2160, 0, 1 };
  }
  uint64_t get_native() const override { return 0; }
  void get_private_data(const uint8_t *, uint64_t *value) const override { *value = reinterpret_cast<uintptr_t>(&state); }
  void set_private_data(const uint8_t *, uint64_t) override {}
  device *get_device() override { return static_cast<device *>(static_cast<api_object *>(&owner)); }
};

// The creation of a game's depth texture: ReShade drops the optimized clear
// value of one reported as changed, so only a D3D11 one is, to let shaders
// read it.
static void check_created_depth_textures()
{
  draw_test_device stand_in;
  auto *const creator = static_cast<device *>(static_cast<api_object *>(&stand_in));
  const resource_desc asked(1920, 1080, 1, 1, format::d32_float, 1, memory_heap::default_, resource_usage::depth_stencil);
  auto desc = asked;
  stand_in.api = device_api::d3d12;
  require_snapshot(!on_create_resource(creator, desc, nullptr, resource_usage::depth_stencil) && desc.usage == asked.usage &&
    desc.texture.format == asked.texture.format, "A D3D12 depth texture was changed at its creation and loses its optimized clear value");
  stand_in.api = device_api::d3d11;
  require_snapshot(on_create_resource(creator, desc, nullptr, resource_usage::depth_stencil) &&
    desc.usage == (asked.usage | resource_usage::shader_resource) && desc.texture.format == format::r32_typeless,
    "A D3D11 depth texture was not made readable by shaders");
}

// A capture ticket can be the last owner of its snapshot (its queue was closed
// after the device was lost), and ReShade reports that texture's release to
// on_destroy_resource on the same thread: no handler may drop a ticket while it
// holds the depth lock.
static void check_ticket_release()
{
  draw_test_device stand_in;
  draw_test_list list(stand_in, true);
  auto *const queue = static_cast<command_queue *>(static_cast<device_object *>(&list));
  stand_in.data.queues.push_back(queue);
  stand_in.data.generic_capture_users.store(1);
  unsigned released = 0, locked = 0;
  const auto give_ticket = [&](resource depth) {
    auto &ticket = stand_in.data.depth_stencil_resources[depth].last_frame_stats.capture_ticket;
    ticket.id = 1;
    ticket.ownership = {reinterpret_cast<const sunshine_streamline::depth_capture::texture_reference *>(&released),
      [&](const void *) {
        ++released;
        if (s_mutex.try_lock()) s_mutex.unlock();
        else ++locked;
      }};
  };
  const resource working = list.state.current_depth_stencil, idle {0x2000};
  give_ticket(working);
  give_ticket(idle);
  on_draw(static_cast<command_list *>(static_cast<device_object *>(&list)), 3, 1, 0, 0);
  on_present(queue, static_cast<swapchain *>(static_cast<device_object *>(&list)), nullptr, nullptr, 0, nullptr);
  require_snapshot(released == 2 && !locked, "A Present kept a passed frame's capture ticket or dropped it under the depth lock");
  give_ticket(idle);
  on_destroy_resource(static_cast<device *>(static_cast<api_object *>(&stand_in)), idle);
  require_snapshot(released == 3 && !locked, "A destroyed depth texture kept its capture ticket or dropped it under the depth lock");
}

extern "C" __declspec(dllexport) BOOL SunshineDepthTestDrawEvents(unsigned draws, sunshine_depth_draw_test_result *output)
{
  if (!output) return FALSE;
  *output = {};
  try
  {
    require_snapshot(draws && draws <= 1000000, "Invalid benchmark workload");
    draw_test_device device;
    device.data.generic_capture_users.store(1);
    const auto measure = [&](bool immediate) {
      draw_test_list list(device, immediate);
      auto *const commands = static_cast<command_list *>(static_cast<device_object *>(&list));
      const double elapsed = nanoseconds_per(draws, [&] { on_draw(commands, 3, 1, 0, 0); });
      const auto &total = list.state.stats_per_used_depth_stencil.at(list.state.current_depth_stencil).total;
      require_snapshot(total.drawcalls == draws && total.vertices == 3 * draws, "Timed draw events were not all recorded");
      return elapsed;
    };
    measure(true); measure(false); // Warm both paths outside reported rounds.
    for (unsigned round = 0; round < output->rounds; ++round)
    {
      output->immediate_ns[round] = measure(true);
      output->recording_ns[round] = measure(false);
    }
    return TRUE;
  }
  catch (const std::exception &error)
  {
    std::snprintf(output->error, sizeof(output->error), "%s", error.what());
    return FALSE;
  }
}

// The test adapters read add-on state the overlay shows; they never change
// selection or inject depth pixels, and the production DLL omits them.
extern "C" __declspec(dllexport) BOOL SunshineDepthTestProviderStatus(effect_runtime *runtime,
  sunshine_streamline::provider::source_status *output)
{
  if (!s_registered || runtime == nullptr || output == nullptr) return FALSE;
  *output = describe_streamline_source(runtime);
  return TRUE;
}

// A copy of the frame record as the present thread left it. Only the test
// add-on has the record (SUNSHINE_GAME3D_FRAME_RECORD) and nothing in it reads
// the record; the provider runtime test compares it with the log and judges
// the continuity invariant with it (test_game3d_continuity.h).
#ifdef SUNSHINE_GAME3D_FRAME_RECORD
extern "C" __declspec(dllexport) BOOL SunshineGame3DTestFrameRecord(effect_runtime *runtime,
  sunshine_game3d::frame_record *output)
{
  if (!s_registered || runtime == nullptr || output == nullptr) return FALSE;
  const auto *record = sunshine_game3d::frame_record_store::writable(runtime);
  if (record == nullptr) return FALSE;
  *output = *record;
  return TRUE;
}
#endif

// Runs call(context) once at the next native depth frame's entry, after the
// UI read the FG mode of that Present and before depth reads it
// (begin_native_frame): a game's FG options call landing inside a Present.
extern "C" __declspec(dllexport) void SunshineGame3DTestOptionsAtDepthFrame(void (*call)(void *), void *context)
{
  options_at_depth_frame_context.store(context, std::memory_order_release);
  options_at_depth_frame.store(call, std::memory_order_release);
}

// The FG mode the runtime's last Present used for UI (its published source
// alpha decision: bit 0 known, bit 1 enabled) and for depth (the provider's
// decision, sunshine_streamline::provider::test_frame_generation_decision),
// and the consumers so far that found no FG snapshot of their Present
// (sunshine_streamline::present_fg_fallbacks).
extern "C" __declspec(dllexport) BOOL SunshineGame3DTestPresentFrameGeneration(effect_runtime *runtime, unsigned *ui, unsigned *depth,
  uint64_t *fallbacks)
{
  if (!s_registered || runtime == nullptr || ui == nullptr || depth == nullptr) return FALSE;
  const auto fg = sunshine_game3d::query_source_alpha_ui(runtime).fg;
  *ui = (fg.known ? 1u : 0u) | (fg.enabled ? 2u : 0u);
  *depth = sunshine_streamline::provider::test_frame_generation_decision(runtime);
  if (fallbacks) *fallbacks = sunshine_streamline::present_fg_fallbacks();
  return TRUE;
}

// The newest depth refusal of the Streamline, NGX or DLSS-G adapters or the
// capture owner, with its contract class (depth_refusal.h). It is recorded
// where the refusal is decided, before any log rate limit, so a runtime case
// reads its reason at once instead of waiting for a log line. The adapters
// are process-wide; serial tells a new refusal from an earlier one.
extern "C" __declspec(dllexport) BOOL SunshineDepthTestLastRefusal(effect_runtime *runtime, sunshine_depth_refusal::record *output)
{
  if (!s_registered || runtime == nullptr || output == nullptr) return FALSE;
  *output = sunshine_depth_refusal::latest();
  return TRUE;
}

// The DEPTH binding and readiness writes (game3d_test_depth_events.h), for a
// fixture to read after each Present: the events after *cursor (a serial; 0
// before the first read), at most capacity of them, oldest first, into out;
// *cursor becomes the serial of the last one copied. *skipped (optional)
// counts the events after the old cursor that the ring had already
// overwritten. Returns the number copied. Process-wide, for every runtime.
extern "C" __declspec(dllexport) unsigned SunshineDepthTestBindingEvents(uint64_t *cursor,
  sunshine_game3d::test::depth_events::event *out, unsigned capacity, uint64_t *skipped)
{
  if (cursor == nullptr || (out == nullptr && capacity != 0)) return 0;
  uint64_t lost = 0;
  const unsigned copied = sunshine_game3d::test::depth_events::read(*cursor, out, capacity, lost);
  if (skipped != nullptr) *skipped = lost;
  return copied;
}

// Whether a native resource is in the Generic depth inventory and was used in
// the current frame. Read-only: it never changes selection.
extern "C" __declspec(dllexport) BOOL SunshineDepthTestTracked(effect_runtime *runtime, uint64_t native_resource, BOOL *tracked)
{
  if (!s_registered || runtime == nullptr || tracked == nullptr)
    return FALSE;
  const auto *device_data = runtime->get_device()->get_private_data<generic_depth_device_data>();
  if (runtime->get_private_data<generic_depth_data>() == nullptr || device_data == nullptr)
    return FALSE;
  const std::shared_lock lock(s_mutex);
  const auto found = device_data->depth_stencil_resources.find(resource { native_resource });
  *tracked = found != device_data->depth_stencil_resources.end() &&
    found->second.last_used_in_frame == device_data->frame_index ? TRUE : FALSE;
  return TRUE;
}

// Calls the real event handlers on an isolated snapshot of this runtime's
// command state. It checks accounting only; no mesh/copy GPU command is issued.
extern "C" __declspec(dllexport) BOOL SunshineDepthTestActivityAccounting(effect_runtime *runtime, uint64_t native_resource)
{
  if (!s_registered || runtime == nullptr || native_resource == 0) return FALSE;
  auto *queue = runtime->get_command_queue();
  if (queue == nullptr) return FALSE;
  auto *cmd = queue->get_immediate_command_list();
  // ReShade's internal D3D12 list does not raise application init_command_list.
  // Own scratch tracking only for this test; issue no commands and remove it on exit.
  const bool temporary_tracking = cmd->get_private_data<state_tracking>() == nullptr;
  if (temporary_tracking) cmd->create_private_data<state_tracking>(false);
  struct release_tracking {
    command_list *cmd;
    bool owned;
    ~release_tracking() { if (owned) cmd->destroy_private_data<state_tracking>(); }
  } tracking {cmd, temporary_tracking};
  auto *ptr = cmd->get_private_data<state_tracking>();
  if (ptr == nullptr) return FALSE;
  auto &state = *ptr;
  struct restore_state {
    state_tracking &state;
    decltype(state.stats_per_used_depth_stencil) stats;
    resource depth;
    viewport view;
    ~restore_state() {
      const std::unique_lock lock(s_mutex);
      state.stats_per_used_depth_stencil = std::move(stats);
      state.current_depth_stencil = depth;
      state.current_viewport = view;
    }
  };
  std::unique_lock lock(s_mutex);
  restore_state saved {state, std::move(state.stats_per_used_depth_stencil), state.current_depth_stencil,
    state.current_viewport};
  state.stats_per_used_depth_stencil.clear();
  state.current_depth_stencil = {native_resource};
  state.current_viewport = {0, 0, 1280, 720, 0, 1};
  lock.unlock();
  const resource target {native_resource};
  bool ok = true;
  const auto checkpoint = [&](const char *label) {
    if (!ok) sunshine_log::message(reshade::log::level::error, label);
    return ok;
  };
  for (const auto type : {indirect_command::dispatch, indirect_command::dispatch_rays})
    ok &= !on_draw_indirect(cmd, type, {}, 0, 3, 0);
  for (const auto type : {indirect_command::unknown, indirect_command::draw, indirect_command::draw_indexed, indirect_command::dispatch_mesh})
    ok &= !on_draw_indirect(cmd, type, {}, 0, 0, 0);
  ok &= !on_dispatch_mesh(cmd, 0, 1, 1) && !on_dispatch_mesh(cmd, 1, 0, 1) && !on_dispatch_mesh(cmd, 1, 1, 0);
  ok &= !on_draw(cmd, 0, 1, 0, 0) && !on_draw_indexed(cmd, 3, 0, 0, 0, 0);
  ok &= state.stats_per_used_depth_stencil.empty();
  if (!checkpoint("Depth activity test: no-op accounting failed")) return FALSE;
  ok &= !on_dispatch_mesh(cmd, 2, 3, 4);
  auto &mesh = state.stats_per_used_depth_stencil[target];
  ok &= mesh.total.has_work() && mesh.total.scene_writes == 1 && mesh.total.mesh_dispatches == 1 && mesh.total.drew() &&
    mesh.total.drawcalls == 0 && mesh.total.vertices == 0 && mesh.total.last_viewport.width == 1280;
  state_tracking merged(false); merged.merge(state);
  ok &= merged.stats_per_used_depth_stencil[target].total.scene_writes == 1 &&
    merged.stats_per_used_depth_stencil[target].total.mesh_dispatches == 1;
  merged.reset(); ok &= merged.stats_per_used_depth_stencil.empty();
  if (!checkpoint("Depth activity test: mesh/merge/reset accounting failed")) return FALSE;
  state.stats_per_used_depth_stencil.clear();
  ok &= !on_draw(cmd, 3, 2, 0, 0) && !on_draw_indexed(cmd, 6, 1, 0, 0, 0);
  for (const auto type : {indirect_command::unknown, indirect_command::draw, indirect_command::draw_indexed, indirect_command::dispatch_mesh})
    ok &= !on_draw_indirect(cmd, type, {}, 0, 2, 0);
  const auto &drawn = state.stats_per_used_depth_stencil[target];
  ok &= drawn.total.drawcalls == 10 && drawn.total.drawcalls_indirect == 8 && drawn.total.vertices == 12 && drawn.total.scene_writes == 0;
  if (!checkpoint("Depth activity test: raster/indirect accounting failed")) return FALSE;
  state.stats_per_used_depth_stencil.clear();
  for (const subresource_box box : {subresource_box{0, 0, 0, 0, 1, 1}, subresource_box{0, 0, 0, 1, 0, 1}, subresource_box{0, 0, 0, 1, 1, 0}}) {
    ok &= !on_copy_texture_region(cmd, {}, 0, &box, target, 0, nullptr, filter_mode::min_mag_mip_point);
    ok &= !on_copy_texture_region(cmd, {}, 0, nullptr, target, 0, &box, filter_mode::min_mag_mip_point);
    ok &= !on_copy_buffer_to_texture(cmd, {}, 0, 0, 0, target, 0, &box);
    ok &= !on_resolve_texture_region(cmd, {}, 0, &box, target, 0, 0, 0, 0, format::unknown);
  }
  ok &= state.stats_per_used_depth_stencil.empty(); // Explicit zero-volume transfers cannot refresh clear-only depth.
  ok &= !on_copy_texture_region(cmd, {}, 0, nullptr, target, 1, nullptr, filter_mode::min_mag_mip_point);
  ok &= state.stats_per_used_depth_stencil.empty(); // A stencil plane or other mip is not the sampled depth.
  if (!checkpoint("Depth activity test: empty/subresource copy accounting failed")) return FALSE;
  ok &= !on_copy_resource(cmd, {}, target);
  ok &= !on_copy_texture_region(cmd, {}, 0, nullptr, target, 0, nullptr, filter_mode::min_mag_mip_point);
  ok &= !on_copy_buffer_to_texture(cmd, {}, 0, 0, 0, target, 0, nullptr);
  ok &= !on_resolve_texture_region(cmd, {}, 0, nullptr, target, 0, 0, 0, 0, format::unknown);
  const auto &copied = state.stats_per_used_depth_stencil[target];
  ok &= copied.total.scene_writes == 4 && copied.total.has_work() &&
    copied.total.drawcalls == 0 && copied.total.vertices == 0 && copied.total.last_viewport.width == 0 &&
    copied.total.mesh_dispatches == 0 && !copied.total.drew(); // A transfer is activity, not a drawn Present.
  if (!checkpoint("Depth activity test: base-depth copy accounting failed")) return FALSE;
  {
    // The same copies as ReShade 6.8 (a destination box only for an offset) and
    // 6.9 (one for every copy with a source box) report them.
    const auto desc = cmd->get_device()->get_resource_desc(target);
    const uint32_t width = desc.texture.width, height = desc.texture.height;
    const subresource_box whole {0, 0, 0, width, height, 1}, half {0, 0, 0, width, height / 2, 1}, offset {1, 0, 0, width + 1, height, 1};
    const auto full = [&](const subresource_box *source_box, const subresource_box *dest_box) {
      on_copy_texture_region(cmd, target, 0, source_box, target, 0, dest_box, filter_mode::min_mag_mip_point);
      return state.stats_per_used_depth_stencil[target].transfer_full;
    };
    ok &= full(nullptr, nullptr) && full(&whole, nullptr) && full(&whole, &whole) &&
      !full(&half, nullptr) && !full(&half, &half) && !full(&whole, &offset) && !full(nullptr, &offset);
  }
  if (!checkpoint("Depth activity test: whole/partial copy box accounting failed")) return FALSE;
  {
    auto *device_data = runtime->get_device()->get_private_data<generic_depth_device_data>();
    if (device_data == nullptr) return FALSE;
    struct restore_demand {
      generic_depth_device_data &data;
      unsigned captures;
      ~restore_demand() { data.generic_capture_users.store(captures); }
    } demand {*device_data, device_data->generic_capture_users.exchange(0)};
    state.stats_per_used_depth_stencil.clear();
    ok &= !on_draw(cmd, 3, 1, 0, 0) && !on_draw_indirect(cmd, indirect_command::draw, {}, 0, 2, 0) &&
      !on_dispatch_mesh(cmd, 1, 1, 1) && !on_copy_resource(cmd, {}, target);
    auto &passive = state.stats_per_used_depth_stencil[target];
    ok &= passive.total.has_work() && passive.total.work_count() == 0 &&
      passive.total.vertices == 0 && passive.total.drawcalls_indirect == 0 && passive.total.last_viewport.width == 1280;
    device_data->generic_capture_users.store(1);
    ok &= !on_draw(cmd, 3, 1, 0, 0) && passive.total.drawcalls == 1 && passive.total.vertices == 3;
    if (!checkpoint("Depth activity test: hidden API counters/Generic capture resume failed")) return FALSE;
  }
  state.stats_per_used_depth_stencil.clear(); state.current_depth_stencil = {};
  ok &= !on_dispatch_mesh(cmd, 1, 1, 1) && state.stats_per_used_depth_stencil.empty();
  return ok ? TRUE : FALSE;
}

// The per-Present trace's queries (test_game3d_present_trace.h), last in this
// file so that its earlier functions compile as before.
#include "game3d_test_render.h"

// Generic's hold and the capture it showed, as this runtime's last Present
// left them (game3d_test_render.h generic_hold), for the per-Present trace.
// Read on the Present thread after the Present, which alone writes them;
// nothing in the add-on reads this copy.
extern "C" __declspec(dllexport) BOOL SunshineDepthTestGenericHold(effect_runtime *runtime,
  sunshine_game3d::test::generic_hold *output)
{
  if (!s_registered || runtime == nullptr || output == nullptr) return FALSE;
  const auto *data = runtime->get_private_data<generic_depth_data>();
  if (data == nullptr) return FALSE;
  *output = {};
  output->held = data->held;
  output->hold_only = data->hold_only;
  output->capture_ready = data->capture_ready;
  output->verdict = static_cast<uint8_t>(data->hold_verdict);
  output->shown_identity = data->shown.record.identity;
  return TRUE;
}

// Generic's selection as this runtime's last Present left it
// (game3d_test_render.h generic_selection): the selection fixture's per-Present
// observation of the selector. Its readiness is the selection's own, the
// readiness bind_generic publishes without the effects' stable copy of a
// rotating source. Read on the Present thread after the Present, which alone
// writes these fields; nothing in the add-on reads this copy.
extern "C" __declspec(dllexport) BOOL SunshineDepthTestGenericSelection(effect_runtime *runtime,
  sunshine_game3d::test::generic_selection *output)
{
  if (!s_registered || runtime == nullptr || output == nullptr) return FALSE;
  const auto *data = runtime->get_private_data<generic_depth_data>();
  if (data == nullptr) return FALSE;
  *output = {};
  output->present = data->native_access_present;
  if (data->selected_shader_resource == 0) return TRUE;
  output->source = data->selected_depth_stencil.handle;
  output->backup = runtime->get_device()->get_resource_from_view(data->selected_shader_resource).handle;
  output->width = data->selected_desc.texture.width;
  output->height = data->selected_desc.texture.height;
  output->format = static_cast<uint32_t>(data->selected_desc.texture.format);
  output->ready = data->capture_ready || data->held;
  output->held = data->held;
  return TRUE;
}

// The capture owner's newest depth_choice for this runtime's presenting
// queue, the consumer queue the provider acquires on, for the per-Present
// trace. False before that queue's first acquisition reached the selection.
extern "C" __declspec(dllexport) BOOL SunshineDepthTestQueueChoice(effect_runtime *runtime,
  sunshine_streamline::depth_capture::depth_choice *output)
{
  if (!s_registered || runtime == nullptr || output == nullptr) return FALSE;
  auto *queue = runtime->get_command_queue();
  return queue != nullptr && sunshine_streamline::depth_capture::choice(queue->get_native(), *output) ? TRUE : FALSE;
}

// The capture id of the end-of-frame capture a native depth-stencil holds for
// the depth frame of its last work (its capture ticket; 0: none). A fixture
// then asks the capture owner whether a slot still holds that capture
// (SunshineStreamlineTestCaptureHeld): the probe-round fixture's release of a
// dropped set's copies. Read-only.
extern "C" __declspec(dllexport) BOOL SunshineDepthTestCaptureTicket(effect_runtime *runtime, uint64_t native_resource, uint64_t *capture)
{
  if (!s_registered || runtime == nullptr || native_resource == 0 || capture == nullptr) return FALSE;
  const auto *device_data = runtime->get_device()->get_private_data<generic_depth_device_data>();
  if (device_data == nullptr) return FALSE;
  const std::shared_lock lock(s_mutex);
  const auto found = device_data->depth_stencil_resources.find(resource { native_resource });
  *capture = 0;
  if (found != device_data->depth_stencil_resources.end() && found->second.last_frame_stats.capture_ticket)
    *capture = found->second.last_frame_stats.capture_ticket.id;
  return TRUE;
}

// The layout epoch a native depth-stencil's preserved crop is at (0: none
// tracked), and whether it is a retained member of the runtime's capture
// set (a member view not retiring). The alternating fixture's overlap
// case: a member drawn with a new crop beside the shown anchor advances
// its epoch on that Present, copied or not (observe_uncopied_member), and
// then leaves the set until it qualifies again. Read-only; on the
// Present's thread between Presents.
extern "C" __declspec(dllexport) BOOL SunshineDepthTestLayoutEpoch(effect_runtime *runtime, uint64_t native_resource, uint64_t *epoch,
  BOOL *member)
{
  if (!s_registered || runtime == nullptr || native_resource == 0 || epoch == nullptr || member == nullptr) return FALSE;
  const auto *data = runtime->get_private_data<generic_depth_data>();
  const auto *device_data = runtime->get_device()->get_private_data<generic_depth_device_data>();
  if (data == nullptr || device_data == nullptr) return FALSE;
  const std::shared_lock lock(s_mutex);
  const auto found = device_data->depth_stencil_resources.find(resource { native_resource });
  *epoch = found != device_data->depth_stencil_resources.end() ? found->second.layout_epoch : 0;
  *member = std::any_of(data->member_views.begin(), data->member_views.end(), [native_resource](const auto &entry) {
    return entry.source.handle == native_resource && entry.view != 0 && !entry.retire_after;
  }) ? TRUE : FALSE;
  return TRUE;
}
