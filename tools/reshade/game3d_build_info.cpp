// SPDX-License-Identifier: GPL-3.0-only
#include "game3d_build_info.h"
#include "game3d_shader_source.h"

namespace sunshine_game3d {
  // CMakeLists.txt defines the revision for this file alone.
  const build_identity build_info {SUNSHINE_GAME3D_BUILD_REVISION, game3d_shader_sha256, __DATE__, __TIME__};
}
