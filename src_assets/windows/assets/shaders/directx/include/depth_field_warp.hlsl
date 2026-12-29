// What the pull-in and the growth share: how firm a cell is and how much larger it is drawn.
#ifndef DEPTH_FIELD_WARP_HLSL
#define DEPTH_FIELD_WARP_HLSL

#include "include/depth_field.hlsl"

Texture2D<float> Base : register(t0);                       // widened shifts, field positions
StructuredBuffer<DepthFieldState> State : register(t1);
StructuredBuffer<uint> Nearest : register(t2);

static const float FAR_SOFTNESS = 0.05f;                    // how loose the background is against near things
static const float GROWTH = 2.8f;                           // of the shift: 1.4 % for every percent between the eyes

float Widened(int2 cell) {
    return Base[(int2)field_origin + clamp(cell, 0, (int2)cells - 1)];
}

// What comes nearer looks larger, the more the nearer it comes. So this follows the depth, all the
// way and without an end.
float Larger(float shift, float far_shift) {
    return GROWTH * max(shift - far_shift, 0.0f);
}

// 1 for the nearest things of this picture, a twentieth and less for a background far behind them.
float FirmnessTop() {
    float rest = 1.0f - asfloat(Nearest[0]);
    return rest * rest + FAR_SOFTNESS;
}

float Firmness(float nearness, float top) {
    float rest = 1.0f - nearness;
    return top / (rest * rest + FAR_SOFTNESS);
}

#endif
