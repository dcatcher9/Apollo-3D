/**
 * @file tests/unit/test_estimator_sources.h
 * @brief The one reader of the depth estimator's source text for the source-text contracts.
 */
#pragma once

#include <gtest/gtest.h>

#include <fstream>
#include <iterator>
#include <string>

// The depth estimator's sources as one text: video_depth_estimator.cpp first, then the files
// split from it. A contract that locates a region by a signature and slices to a following
// anchor needs both in one file; a count or an absence check covers every file. Line endings
// are normalized to LF, so the contracts do not depend on the checkout's newline policy.
inline std::string read_video_depth_estimator_sources() {
  std::string sources;
  for (const auto *name : {
         "video_depth_estimator.cpp",
         "video_depth_estimator_authentication.cpp",
         "host_sbs/root_completion.h",
         "host_sbs/depth_diagnostics.h",
       }) {
    std::ifstream input(std::string {SUNSHINE_SOURCE_DIR "/src/"} + name, std::ios::binary);
    std::string source {
      std::istreambuf_iterator<char> {input},
      std::istreambuf_iterator<char> {}
    };
    std::erase(source, '\r');
    EXPECT_FALSE(source.empty()) << name;
    sources += source;
  }
  return sources;
}
