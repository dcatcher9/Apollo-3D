// Shared by every pass that turns the network's depth into the two eyes' picture places.
//
// Units: a "cell" is one point of the depth field. The passes work on the picture's own cells
// (without the letterbox around a video region); only the published textures use field positions.
// Shifts are shares of the picture's width for one eye, positive = in front of the screen.
#ifndef DEPTH_FIELD_HLSL
#define DEPTH_FIELD_HLSL

// DepthFieldState, the contract's tag and the limits the renderer relies on.
#include "include/depth_coordinate_v2_contract.generated.hlsl"
#include "include/scene_depth.hlsl"

// Mirrors depth_field::picture_constants_t.
cbuffer DepthFieldPicture : register(b0) {
    uint2 cells;          // the picture
    uint2 field_cells;    // the whole field
    uint2 field_origin;   // first cell of the picture inside the field
    uint2 cut_cells;      // points of the small picture that looks for cuts
    uint2 clock;          // time of this picture in microseconds, low and high word
    float in_front;       // nearest things in front of the screen, % of the width, both eyes together
    float behind;         // far end behind the screen, % of the width, both eyes together
    float4 picture_inset; // visible margins relative to the analysis, left/top/right/bottom
};

// Mirrors depth_field::grid_constants_t.
cbuffer DepthFieldGrid : register(b1) {
    uint2 size;           // this grid
    uint2 coarse;         // the next coarser one
    uint mode;
    uint turns;           // the solver's, each of one half of the chequerboard
    float soft;           // between two grids: 0.25 linear, 0 cells move four by four
    float stride;         // of a turn: 1 is as far as the equation says
};

// Written out because the compiler may drop isnan().
bool DepthFieldNumber(float value) {
    return (asuint(value) & 0x7f800000u) != 0x7f800000u;
}

float DepthFieldStep(float from, float to, float value) {
    float t = saturate((value - from) / (to - from));
    return t * t * (3.0f - 2.0f * t);
}

// Where the far end stands, as a shift.
float DepthFieldFarShift(float page) {
    return -behind * page / 200.0f;
}

// 0 at the far end, 1 from where the near things of a scene stand. Measured against the setting, so
// that a shallow and a deep one tell near from far alike.
float DepthFieldNearness(float shift, float far_shift) {
    return saturate((shift - far_shift) / (0.0044f * max(SceneDepth(in_front + behind), 0.1f)));
}

#endif
