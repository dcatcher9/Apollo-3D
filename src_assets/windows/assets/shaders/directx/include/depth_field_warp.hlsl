// Shared surface compliance and placement length. No target scale.
#ifndef DEPTH_FIELD_WARP_HLSL
#define DEPTH_FIELD_WARP_HLSL

#include "include/depth_field.hlsl"

Texture2D<float> Base : register(t0);                       // widened shifts, field positions
StructuredBuffer<DepthFieldState> State : register(t1);
StructuredBuffer<uint> Nearest : register(t2);

static const float FAR_SOFTNESS = 0.05f;                    // how loose the background is against near things
static const float PLACEMENT_REACH = 300.0f;
static const float OUTLINE_FROM = 0.6f;
static const float OUTLINE_TO = 1.2f;

float SurfaceBond(float jump) {
    return 1.0f - DepthFieldStep(OUTLINE_FROM, OUTLINE_TO, abs(jump));
}

float Widened(int2 cell) {
    return Base[(int2)field_origin + clamp(cell, 0, (int2)cells - 1)];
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

// Place the two normal springs at the visible edges in this grid's units.
// Share a fractional edge between neighbouring centres. A zero margin
// puts the full spring on the outermost cell, including an odd last block.
float PlacementTie(float firm, float reach, float at, float last, float2 margins) {
    float2 distance = float2(at, last - at);
    float2 weight = saturate(1.0f - abs(distance - min(margins, last)));
    float compliance = FAR_SOFTNESS * max(0.0f, rcp(firm) - 1.0f);
    return sqrt(firm) / (reach * reach) + compliance / reach * (weight.x + weight.y);
}

#endif
