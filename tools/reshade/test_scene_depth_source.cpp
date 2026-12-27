// SPDX-License-Identifier: GPL-3.0-only
#include "scene_depth_source.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
  using namespace sunshine_scene_depth;

  void require(bool condition, const char *message) {
    if (!condition) { std::fprintf(stderr, "FAIL %s\n", message); std::exit(1); }
  }
  // The FG source id as every site built it before source_key, pinned apart
  // from encode_source_id: logs and Dump 3D packages carry this value.
  constexpr std::uint64_t legacy_fg(std::uint32_t viewport) { return (std::uint64_t{1} << 63) | viewport; }
  constexpr std::uint32_t viewports[] = {0, 1, 2, 7, UINT32_MAX};
  // A key as a frame carries it: its provider, viewport and source_id.
  struct carried {
    provider_kind provider;
    source_key key;
  };
  // The test's inverse of encode_source_id: the key of a frame's provider,
  // viewport and source_id. A frame is never Generic's. No production code
  // decodes a source_id.
  constexpr source_key decode_source_id(provider_kind provider, std::uint32_t viewport, std::uint64_t id) {
    if (provider == provider_kind::streamline && id == legacy_fg(viewport)) return fg_depth_key(viewport);
    return {source_role::scene_depth, reporting_api(provider), viewport, id};
  }
}

int main() {
  static_assert(encode_source_id(fg_depth_key(2)) == legacy_fg(2), "FG depth's legacy source id changed");
  // Legacy encoding unchanged: FG depth (1 << 63) | viewport, Streamline
  // scene depth zero, NGX its feature generation.
  for (const auto viewport : viewports) {
    const auto key = fg_depth_key(viewport);
    require(key.role == source_role::fg_depth && key.api == source_api::streamline && key.viewport == viewport && !key.id,
      "An FG key names more than its role, Streamline and its viewport");
    require(encode_source_id(key) == legacy_fg(viewport), "FG depth's legacy source id changed");
    require(!encode_source_id({source_role::scene_depth, source_api::streamline, viewport}),
      "Streamline scene depth's legacy source id is no longer zero");
    for (const std::uint64_t generation : {std::uint64_t{1}, std::uint64_t{41}})
      require(encode_source_id({source_role::scene_depth, source_api::ngx, viewport, generation}) == generation,
        "NGX's legacy source id is no longer its feature generation");
  }
  // Every key a frame carries today, per viewport: FG and scene depth from
  // Streamline, and NGX features, one of whose generations equals that
  // viewport's FG id.
  std::vector<carried> keys;
  for (const auto viewport : viewports) {
    keys.push_back({provider_kind::streamline, fg_depth_key(viewport)});
    keys.push_back({provider_kind::streamline, {source_role::scene_depth, source_api::streamline, viewport}});
    for (const std::uint64_t generation : {std::uint64_t{1}, std::uint64_t{41}, legacy_fg(viewport)})
      keys.push_back({provider_kind::ngx, {source_role::scene_depth, source_api::ngx, viewport, generation}});
  }
  // Round trip: a frame's provider, viewport and source_id name its key.
  for (const auto &value : keys)
    require(reporting_api(value.provider) == value.key.api &&
        decode_source_id(value.provider, value.key.viewport, encode_source_id(value.key)) == value.key,
      "A frame's provider, viewport and source_id no longer name its key");
  // Unique per role, API and viewport: two keys never share a frame's
  // provider, viewport and source_id.
  for (std::size_t i = 0; i != keys.size(); ++i)
    for (std::size_t j = i + 1; j != keys.size(); ++j) {
      const auto &a = keys[i], &b = keys[j];
      require(a.key != b.key, "Two fixture keys are equal");
      require(a.provider != b.provider || a.key.viewport != b.key.viewport ||
          encode_source_id(a.key) != encode_source_id(b.key),
        "Two sources share one provider, viewport and source_id");
    }
  // One camera: a viewport's FG depth and scene depth. Another viewport's FG
  // id, any other id and every NGX feature (one whose generation equals the
  // FG id included) name their own.
  for (const auto viewport : viewports) {
    for (const std::uint64_t id : {std::uint64_t{0}, legacy_fg(viewport)})
      require(!camera_source_id(provider_kind::streamline, viewport, id), "A viewport's two depth copies are not one camera's");
    for (const std::uint64_t id : {std::uint64_t{1}, legacy_fg(viewport ^ 1)})
      require(camera_source_id(provider_kind::streamline, viewport, id) == id, "Another source joined the viewport's camera");
    for (const std::uint64_t id : {std::uint64_t{1}, std::uint64_t{41}, legacy_fg(viewport)})
      require(camera_source_id(provider_kind::ngx, viewport, id) == id, "An NGX feature joined the viewport's camera");
  }
  // One projection: equal up to the last bits a rebuilt matrix differs in (one
  // step of the offset where it is near 1, a camera that is not reversed).
  // Another near or far plane is another projection, also by the four steps of
  // 2^-23 between Battlefield 6's menu and its play.
  constexpr double offset = -2.86102295e-05, scale = .200005725; // The Witcher 3.
  constexpr double step = 0x1p-23;
  require(same_projection(offset, scale, offset, scale) && same_projection(0, 1, 0, 1) &&
      same_projection(1.00001001, -.00100001006, 1.00001001 + step, -.00100001006 * (1 + 5e-7)),
    "A rebuilt matrix was another projection");
  require(!same_projection(-5 * step, .0600000359, -step, .0600000061), "Battlefield 6's menu and play had one projection");
  require(!same_projection(offset, scale, offset, scale * (1 + 1e-4)) && !same_projection(offset, scale, offset + 1e-5, scale) &&
      !same_projection(offset, scale, offset, .02) && !same_projection(offset, scale, 2 * offset, scale) &&
      !same_projection(offset, scale, 0, scale) && !same_projection(offset, scale, -offset, scale) &&
      !same_projection(offset, scale, offset, -scale),
    "Another camera's projection was the same");
  // The bars around a picture of another shape than the swapchain's, whatever
  // size it has. The shapes agree within one percent, and a picture whose shape
  // no API states has none, whatever part of a texture its depth fills.
  using sides = std::array<std::uint32_t, 2>; // Columns on each side, rows above and below.
  const auto bars = [](std::uint32_t picture_width, std::uint32_t picture_height, std::uint32_t width, std::uint32_t height,
      const extent &active = {0, 0, 1280, 1080}) {
    frame value;
    if (picture_height) value.picture_aspect = float(picture_width) / picture_height;
    return view_bars(value, active, width, height);
  };
  require(bars(2560, 1072, 2560, 1440) == sides{0, 184} && bars(1280, 536, 2560, 1440) == sides{0, 184} &&
      bars(3840, 2076, 3840, 2160) == sides{0, 42}, "A wide picture has no bars above and below");
  require(bars(2560, 1440, 3440, 1440) == sides{440, 0} && bars(3384, 1440, 3440, 1440) == sides{28, 0} &&
      bars(1440, 1080, 1920, 1080) == sides{240, 0}, "A narrow picture has no bars at its sides");
  require(bars(3840, 2160, 3840, 2160) == sides{} && bars(1707, 960, 2560, 1440) == sides{} &&
      bars(1920, 1088, 1920, 1080) == sides{} && bars(3440, 1440, 3456, 1440) == sides{},
    "Rounding gave a picture bars");
  require(bars(0, 0, 2560, 1440) == sides{} && bars(0, 1072, 2560, 1440) == sides{} && bars(2560, 1072, 0, 0) == sides{},
    "A shape that is not stated gave a picture bars");
  // A depth of the swapchain's shape covers the whole image, so whatever the
  // camera states, the bars around its view are in that depth already.
  require(bars(2560, 1072, 2560, 1440, {0, 0, 1707, 960}) == sides{} && bars(2160, 2160, 3840, 2160, {8, 4, 2228, 1256}) == sides{} &&
      bars(2560, 1440, 3440, 1440, {0, 0, 1720, 720}) == sides{}, "A depth of the whole image was placed between bars");
  require(bars(2560, 1072, 2560, 1440, {0, 0, 1707, 715}) == sides{0, 184} &&
      bars(2560, 1440, 3440, 1440, {0, 0, 1280, 720}) == sides{440, 0}, "A depth of the picture alone has no bars around it");
  // Decoding is exact: any value re-encodes to itself, and only the frame's
  // own viewport's FG id from Streamline is FG depth.
  for (const auto provider : {provider_kind::streamline, provider_kind::ngx})
    for (const auto viewport : viewports) {
      const std::uint64_t ids[] = {0, 1, legacy_fg(0), legacy_fg(viewport), legacy_fg(viewport) | (std::uint64_t{1} << 40), UINT64_MAX};
      for (const auto id : ids) {
        const auto key = decode_source_id(provider, viewport, id);
        require(encode_source_id(key) == id && key.viewport == viewport && key.api == reporting_api(provider),
          "A decoded key does not re-encode to its source_id");
        require((key.role == source_role::fg_depth) == (provider == provider_kind::streamline && id == legacy_fg(viewport)),
          "A source_id decoded as FG depth outside its own viewport or Streamline");
      }
    }
  std::puts("PASS source keys: legacy encoding, round trip, uniqueness per role, API and viewport, exact decoding; bars around a "
    "picture of another shape");
}
