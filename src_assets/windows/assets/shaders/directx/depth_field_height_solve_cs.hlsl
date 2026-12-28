// The equation of the growth up and down: near things are firm, the background is soft
// (depth_field_height_cs.hlsl, links_main).
// Its ties are so loose that the coarsest grid has to be solved to the end.
#define DEPTH_FIELD_SMALL_TURNS 52u
#include "include/depth_field_solve.hlsl"
