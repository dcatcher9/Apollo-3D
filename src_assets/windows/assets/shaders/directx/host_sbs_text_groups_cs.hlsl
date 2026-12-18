// Spatial text groups of a matte bound as a texture. The passes and their entry points
// (seed_main, seed_large_main, link_main, flatten_main, filter_main) are in the shared header.
Texture2D<uint> Matte : register(t0);
uint Marked(uint2 q) { return Matte[q]; }
bool ActiveRow(uint y) { return true; }

#include "include/host_sbs_text_groups_common.hlsl"
