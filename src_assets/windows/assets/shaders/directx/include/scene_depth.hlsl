// How deep a scene gets for the two numbers of the depth setting. `total` is In front + Behind, and
// everything is in percent of the picture's width for both eyes together.
#ifndef SCENE_DEPTH_HLSL
#define SCENE_DEPTH_HLSL

// The share of the depth asked for that a scene gets: all of it at first, ever less towards the top.
// There more depth tears outlines and smears the sides, and things hardly look nearer for it. There
// is no end to it, only a level that is never reached.
float SceneDepthShare(float total) {
    float asked = total / 1.15f;
    return rsqrt(1.0f + asked * asked / (16.0f * 16.0f));
}

// From the far end of a scene to where its near things begin.
float SceneDepth(float total) {
    return total / 1.15f * SceneDepthShare(total);
}

#endif
