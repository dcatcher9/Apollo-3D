// In front + Behind in percent of the picture width, both eyes together.
#ifndef SCENE_DEPTH_HLSL
#define SCENE_DEPTH_HLSL

// Rates per unit of strength. The scene approaches the existing pull scale.
// The relief has a linear part and a saturating part. Both rates are finite at zero.
float2 SceneRates(float total) {
    float x = total / (1.15f * 6.0f);
    // Integral of the slope sech^2, with the analytic limit at zero.
    float share = x > 0.0f ? tanh(x) / x : 1.0f;
    return float2(share / 1.15f,
                  0.5f + 2.4f * rsqrt(1.0f + total * total));
}

float SceneDepth(float total) {
    return total * SceneRates(total).x;
}
#endif
