/**
 * @file tests/unit/test_primary_display_support.h
 * @brief The in-memory CCD and journal adapter and the helpers shared by the test_primary_display*.cpp files.
 */

#pragma once

#include "../tests_common.h"
#include "src/platform/windows/exclusive_display_reconcile_retry.h"
#include "src/platform/windows/primary_display_manager.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>

namespace {
  using namespace platf::primary_display::detail;

  snapshot_t make_snapshot(const layout_t &positions, bool virtual_aware = true) {
    snapshot_t result;
    for (size_t i = 0; i < positions.size(); ++i) {
      DISPLAYCONFIG_PATH_INFO path {};
      path.flags = DISPLAYCONFIG_PATH_ACTIVE;
      path.sourceInfo.adapterId = {1, 0};
      path.sourceInfo.id = static_cast<UINT32>(i);
      path.targetInfo.adapterId = {1, 0};
      path.targetInfo.id = static_cast<UINT32>(10 + i);
      path.targetInfo.targetAvailable = TRUE;
      path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
      path.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
      path.targetInfo.refreshRate = {60000, 1000};
      path.targetInfo.outputTechnology = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL;
      path.sourceInfo.modeInfoIdx = static_cast<UINT32>(result.modes.size());
      path.targetInfo.modeInfoIdx = static_cast<UINT32>(result.modes.size() + 1);
      if (virtual_aware) {
        path.flags |= DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE;
        path.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
        path.sourceInfo.sourceModeInfoIdx = static_cast<UINT32>(result.modes.size());
        path.targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
        path.targetInfo.targetModeInfoIdx = static_cast<UINT32>(result.modes.size() + 1);
      }
      DISPLAYCONFIG_MODE_INFO source {};
      source.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
      source.adapterId = path.sourceInfo.adapterId;
      source.id = path.sourceInfo.id;
      source.sourceMode.position = {positions[i].x, positions[i].y};
      source.sourceMode.width = 1920;
      source.sourceMode.height = 1080;
      source.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
      DISPLAYCONFIG_MODE_INFO target {};
      target.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
      target.adapterId = path.targetInfo.adapterId;
      target.id = path.targetInfo.id;
      result.paths.push_back(path);
      result.modes.push_back(source);
      result.modes.push_back(target);
      result.device_paths.push_back(positions[i].device_path);
      result.colors.push_back(platf::display_config::advanced_color_state_t {true, false, false, false, false, 8, DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR});
    }
    return result;
  }

  const layout_t baseline {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}, {L"virtual", 1920, -200}};

  struct fake_io_t {
    snapshot_t current = make_snapshot(baseline);
    std::optional<journal_t> journal;
    snapshot_t catalog = make_snapshot(baseline);
    std::optional<snapshot_t> available_override;
    bool load_ok = true;
    bool save_ok = true;
    bool clear_ok = true;
    bool apply_ok = true;
    bool ignore_apply = false;
    bool reset_colors_on_apply = false;
    bool color_set_ok = true;
    // Queries after an accepted color request before the fake reports it, as Windows can.
    int color_report_delay = 0;

    struct pending_color_t {
      UINT32 target_id = 0;
      platf::display_config::advanced_color_state_t color;
      int queries_left = 0;
    };

    std::vector<pending_color_t> pending_colors;
    int query_count = 0;
    int mutate_on_query = 0;
    std::set<int> failed_queries;
    std::function<void(snapshot_t &)> mutation;
    std::function<void(snapshot_t &)> applied_mutation;
    std::set<std::wstring> preserved_exclusive;
    std::vector<std::string> events;

    io_t io() {
      return {
        [this]() -> std::optional<snapshot_t> {
          events.push_back("query");
          const int current_query = ++query_count;
          for (auto &pending : pending_colors) {
            if (--pending.queries_left > 0) {
              continue;
            }
            for (size_t i = 0; i < current.paths.size(); ++i) {
              if (current.paths[i].targetInfo.id == pending.target_id) {
                current.colors[i] = pending.color;
              }
            }
          }
          std::erase_if(pending_colors, [](const auto &pending) {
            return pending.queries_left <= 0;
          });
          if (current_query == mutate_on_query && mutation) {
            mutation(current);
          }
          if (failed_queries.contains(current_query)) {
            return std::nullopt;
          }
          return current;
        },
        [this](snapshot_t next) {
          events.push_back("apply");
          EXPECT_TRUE(journal.has_value()) << "A durable recovery record must precede every CCD mutation";
          if (!ignore_apply) {
            current = std::move(next);
            if (reset_colors_on_apply) {
              for (auto &color : current.colors) {
                color = platf::display_config::advanced_color_state_t {true, false, false, false, false, 8, DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR};
              }
            }
            if (applied_mutation) {
              applied_mutation(current);
            }
          }
          return apply_ok;
        },
        [this]() {
          events.push_back("load");
          return load_result_t {load_ok, journal};
        },
        [this](const journal_t &value) {
          events.push_back("save");
          if (save_ok) {
            journal = value;
          }
          return save_ok;
        },
        [this]() {
          events.push_back("clear");
          if (clear_ok) {
            journal.reset();
          }
          return clear_ok;
        },
        [this]() -> std::optional<snapshot_t> {
          events.push_back("query_all");
          if (available_override) {
            return available_override;
          }
          auto result = current;
          for (size_t i = 0; i < catalog.paths.size(); ++i) {
            if (std::ranges::find(current.device_paths, catalog.device_paths[i]) != current.device_paths.end()) {
              continue;
            }
            auto path = catalog.paths[i];
            path.flags &= ~DISPLAYCONFIG_PATH_ACTIVE;
            path.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            path.sourceInfo.id += 100;
            path.targetInfo.id += 1000;
            result.paths.push_back(path);
            result.device_paths.push_back(catalog.device_paths[i]);
          }
          result.colors.resize(result.paths.size());
          return result;
        },
        [this](const DISPLAYCONFIG_PATH_INFO &path, const platf::display_config::advanced_color_state_t &color) {
          events.push_back("set_color");
          if (!color_set_ok) {
            return false;
          }
          for (size_t i = 0; i < current.paths.size(); ++i) {
            const auto &candidate = current.paths[i];
            if (candidate.targetInfo.id == path.targetInfo.id && candidate.targetInfo.adapterId.HighPart == path.targetInfo.adapterId.HighPart && candidate.targetInfo.adapterId.LowPart == path.targetInfo.adapterId.LowPart) {
              if (color_report_delay > 0) {
                pending_colors.push_back({path.targetInfo.id, color, color_report_delay});
              } else {
                current.colors[i] = color;
              }
              return true;
            }
          }
          return false;
        },
        [this](const DISPLAYCONFIG_PATH_INFO &, std::wstring_view identity) {
          return preserved_exclusive.contains(std::wstring(identity));
        },
      };
    }
  };

  struct cursor_probe_t {
    fake_io_t display;
    std::optional<POINT> cursor;
    unsigned cursor_queries = 0;
    bool cursor_set_ok = true;
    std::vector<POINT> cursor_sets;

    io_t io() {
      auto result = display.io();
      result.query_cursor = [this]() {
        ++cursor_queries;
        return cursor;
      };
      result.set_cursor = [this](POINT point) {
        cursor_sets.push_back(point);
        if (cursor_set_ok) {
          cursor = point;
        }
        return cursor_set_ok;
      };
      return result;
    }
  };

  struct physical_restore_probe_t {
    fake_io_t display;
    unsigned ordinary_applies = 0;
    unsigned physical_restore_applies = 0;

    io_t io() {
      auto result = display.io();
      const auto apply = result.apply;
      result.apply = [this, apply](snapshot_t snapshot) {
        ++ordinary_applies;
        return apply(std::move(snapshot));
      };
      result.apply_physical_restore = [this, apply](snapshot_t snapshot) {
        ++physical_restore_applies;
        return apply(std::move(snapshot));
      };
      return result;
    }
  };

  size_t named_index(const snapshot_t &snapshot, std::wstring_view identity) {
    const auto found = std::ranges::find(snapshot.device_paths, identity);
    EXPECT_NE(found, snapshot.device_paths.end());
    return static_cast<size_t>(found - snapshot.device_paths.begin());
  }

  void set_display_mode(snapshot_t &snapshot, std::wstring_view identity, UINT32 width, UINT32 height, UINT32 refresh) {
    auto &path = snapshot.paths[named_index(snapshot, identity)];
    auto &source = snapshot.modes[path.sourceInfo.sourceModeInfoIdx].sourceMode;
    source.width = width;
    source.height = height;
    path.targetInfo.refreshRate = {refresh, 1};
    path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    auto &signal = snapshot.modes[path.targetInfo.targetModeInfoIdx].targetMode.targetVideoSignalInfo;
    signal.pixelRate = static_cast<UINT64>(width) * height * refresh;
    signal.activeSize = {width, height};
    signal.totalSize = {width, height};
    signal.hSyncFreq = {height * refresh, 1};
    signal.vSyncFreq = {refresh, 1};
    signal.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
  }

  inline void expect_positions(const snapshot_t &snapshot, const layout_t &expected) {
    const auto actual = inspect(snapshot);
    ASSERT_TRUE(actual);
    ASSERT_EQ(actual->size(), expected.size());
    for (const auto &position : expected) {
      const auto index = named_index(snapshot, position.device_path);
      ASSERT_LT(index, actual->size());
      EXPECT_EQ(actual->at(index).x, position.x);
      EXPECT_EQ(actual->at(index).y, position.y);
    }
  }

  inline void start_exclusive(fake_io_t &fake) {
    manager_t manager(fake.io());
    ASSERT_TRUE(manager.prepare(true));
    ASSERT_TRUE(manager.bind_pending(L"virtual"));
    ASSERT_TRUE(manager.promote(L"virtual", true));
    ASSERT_EQ(fake.current.paths.size(), 1u);
    ASSERT_EQ(fake.current.device_paths[0], L"virtual");
  }
}  // namespace
