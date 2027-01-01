// Ordinary Host SBS renderer: both eyes of the picture side by side, with the letters over them.
//
// SourcePlace gives the geometric origin. At a confirmed soft edge the scene can also take
// colour from the local foreground before the letters are drawn.
// Without a finished depth state the current picture is drawn flat.

// The entry point, main_ps, is in the shared header; the P010 entry calls the same function.
#include "include/sbs_reprojection_v2_common.hlsl"
