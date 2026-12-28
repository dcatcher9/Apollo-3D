// The equation of the shapes inside surfaces: every link counts the same, only the tie to zero
// differs (depth_field_shape_cs.hlsl, wish_main).
#define DEPTH_FIELD_PLAIN_LINKS
#define DEPTH_FIELD_SMALL_TURNS 20u
#include "include/depth_field_solve.hlsl"
