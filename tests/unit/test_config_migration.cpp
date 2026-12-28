/**
 * @file tests/unit/test_config_migration.cpp
 * @brief Tests for retired host configuration boundaries.
 */

#include <src/config.h>
#include <src/stereo_depth_settings.h>

#include "../tests_common.h"

TEST(ConfigMigration, RetiredOptionIsConsumedDuringParsing) {
  const auto parsed = config::parse_config(
    "sunshine_name = XR host\n"
    "sbs_3d_foreground_subtitles = enabled\n"
    "virtual_display_restart_explorer = enabled\n"
  );

  EXPECT_FALSE(parsed.contains("sbs_3d_foreground_subtitles"));
  EXPECT_EQ(parsed.at("sunshine_name"), "XR host");
  EXPECT_EQ(parsed.at("virtual_display_restart_explorer"), "enabled");
}

TEST(ConfigMigration, OnlyTheExactRetiredOptionIsScrubbed) {
  EXPECT_TRUE(config::is_retired_config_option("sbs_3d_foreground_subtitles"));
  EXPECT_TRUE(config::is_retired_config_option("sbs_3d_pop_strength"));
  for (const std::string_view other : {
         "sbs_3d_subtitle_apps",
         "sbs_3d_foreground",
         "SBS_3D_Foreground_Subtitles",
         "local_ar_mode",
         "local_ar_host_depth_front",
         "local_monitor_screen_width",
       }) {
    EXPECT_FALSE(config::is_retired_config_option(other)) << other;
  }
}

TEST(ConfigMigration, AnotherVersionsStrengthNeitherCountsNorIsAnUnknownOption) {
  auto parsed = config::parse_config(
    "sbs_3d_volume = enabled\n"
    "local_ar_pop_strength = 3.00\n"
    "local_ar_volume_percent = 200\n"
    "local_ar_zero_adjustment = -0.10\n"
    "local_monitor_pop_strength = 1.50\n"
    "local_monitor_volume_percent = 0\n"
    "local_monitor_zero_adjustment = 0.80\n"
  );
  EXPECT_TRUE(parsed.empty());
  for (const auto screen : stereo_depth_settings::screens) {
    const auto saved = config::parse_screen_depth(parsed, screen);
    for (const auto &depth : saved.depth) {
      EXPECT_FALSE(depth);
    }
    EXPECT_EQ(saved.width, 0.0);
  }
}
