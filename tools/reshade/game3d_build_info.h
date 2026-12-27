// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Which build this is, for Dump 3D's build block. Only game3d_build_info.cpp
// is compiled with these values, so a commit recompiles that one small file
// and not the dump.
namespace sunshine_game3d {
  struct build_identity {
    const char *revision, *shader_sha256, *date, *time;
  };
  extern const build_identity build_info;
}
