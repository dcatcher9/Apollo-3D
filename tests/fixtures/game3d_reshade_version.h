// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <Windows.h>

namespace game3d_fixture {
  // Writes the ReShade of game3d_reshade_version.rc with another version in its file.
  inline void write_reshade(const std::filesystem::path &file, const WORD major, const WORD minor, const WORD patch) {
    std::ifstream fixture(SUNSHINE_TEST_RESHADE_DLL, std::ios::binary);
    std::string image {std::istreambuf_iterator<char>(fixture), std::istreambuf_iterator<char>()};
    const DWORD signature = VS_FFI_SIGNATURE;
    const auto info = image.find(std::string(reinterpret_cast<const char *>(&signature), sizeof(signature)));
    ASSERT_NE(info, std::string::npos);
    const DWORD version[] {MAKELONG(minor, major), MAKELONG(0, patch)};
    static_assert(offsetof(VS_FIXEDFILEINFO, dwFileVersionLS) == offsetof(VS_FIXEDFILEINFO, dwFileVersionMS) + sizeof(DWORD));
    image.replace(info + offsetof(VS_FIXEDFILEINFO, dwFileVersionMS), sizeof(version), reinterpret_cast<const char *>(version), sizeof(version));
    std::ofstream(file, std::ios::binary) << image;
  }
}  // namespace game3d_fixture
