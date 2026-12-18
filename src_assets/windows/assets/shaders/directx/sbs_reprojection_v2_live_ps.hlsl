// Ordinary Host SBS renderer: authenticated bounded Base inverse.
//
// The producer supplies a signed, one-eye displacement in source-U units whose horizontal slope
// is strictly below one. Each eye map therefore has one inverse; an at-most-11-step fixed-point
// solve supplies the ordinary scene source coordinate. The solve may stop only when the next source coordinate
// has exactly the same IEEE-754 bits. Invalid or unauthenticated state renders the current color
// frame through identity so a producer fault can never expose stale pixels or legacy geometry.

// The entry point, main_ps, is in the shared header; the P010 entry calls the same function.
#include "include/sbs_reprojection_v2_common.hlsl"
