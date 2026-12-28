// Shared by every pass that turns the network's depth into the two eyes' picture places.
//
// Units: a "cell" is one point of the depth field. The passes work on the picture's own cells
// (without the letterbox around a video region); only the published textures use field positions.
// Shifts are shares of the picture's width for one eye, positive = in front of the screen.
#ifndef DEPTH_FIELD_HLSL
#define DEPTH_FIELD_HLSL

// DepthFieldState, the contract's tag and the limits the renderer relies on.
#include "include/depth_coordinate_v2_contract.generated.hlsl"

// Mirrors depth_field::picture_constants_t.
cbuffer DepthFieldPicture : register(b0) {
    uint2 cells;          // the picture
    uint2 field_cells;    // the whole field
    uint2 field_origin;   // first cell of the picture inside the field
    uint2 cut_cells;      // points of the small picture that looks for cuts
    uint2 clock;          // time of this picture in microseconds, low and high word
    float in_front;       // nearest things in front of the screen, % of the width, both eyes together
    float behind;         // far end behind the screen, % of the width, both eyes together
    float window;         // a picture in a window gets its depth times this
    float3 picture_reserved;
};

// Mirrors depth_field::grid_constants_t.
cbuffer DepthFieldGrid : register(b1) {
    uint2 size;           // this grid
    uint2 coarse;         // the next coarser one
    uint parity;          // which half of the chequerboard is worked on
    uint mode;
    uint2 grid_reserved;
    float4 across;        // links sideways: inside, last one; shares of a row: inside, last row
    float4 down;          // links up and down: inside, last one; shares of a column: inside, last one
    float4 coarse_across; // the same for the next coarser grid
    float4 coarse_down;
};

// The pull-in and the growth measure nearness against this shift, whatever the setting.
static const float NEAR_SHIFT = 0.019f;
static const float FAR_SOFTNESS = 0.05f;           // how loose the background is against near things
static const float GROWTH = 0.06f;                 // near things get this much larger

// Written out because the compiler may drop isnan().
bool DepthFieldNumber(float value) {
    return (asuint(value) & 0x7f800000u) != 0x7f800000u;
}

float DepthFieldStep(float from, float to, float value) {
    float t = saturate((value - from) / (to - from));
    return t * t * (3.0f - 2.0f * t);
}

// The pull-in goes on from the last picture's answer. After a cut or a large step of the setting
// that is too far off, so the coarser grids are solved first.
bool DepthFieldStartsAnew(DepthFieldState state) {
    return state.restart != 0u ||
        abs(in_front * window - state.in_front * state.window) + abs(behind * window - state.behind * state.window) > 0.25f;
}

// Where the far end stands, as a shift.
float DepthFieldFarShift(float page) {
    return -behind * page * window / 200.0f;
}

#endif
