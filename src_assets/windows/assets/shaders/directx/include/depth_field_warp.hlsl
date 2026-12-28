// What the pull-in and the growth share: how near a cell is and how firm that makes it.
#ifndef DEPTH_FIELD_WARP_HLSL
#define DEPTH_FIELD_WARP_HLSL

#include "include/depth_field.hlsl"

Texture2D<float> Base : register(t0);                       // widened shifts, field positions
StructuredBuffer<DepthFieldState> State : register(t1);
StructuredBuffer<uint> Nearest : register(t2);

float Widened(int2 cell) {
    return Base[(int2)field_origin + clamp(cell, 0, (int2)cells - 1)];
}

float Nearness(float shift, float far_shift) {
    return saturate((shift - far_shift) / NEAR_SHIFT);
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
