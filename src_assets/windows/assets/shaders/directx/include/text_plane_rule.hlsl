// SPDX-License-Identifier: GPL-3.0-only
// How far in front of the screen a plane of text sits over a scene. This is the one place that
// holds the rule, for both of its users:
//
// - Host 3D subtitles: host_sbs_subtitle_locator_cs.hlsl, which places the subtitle plane on
//   the GPU from the covers of the text its detector finds.
// - The text of a Game 3D text game: host_sbs_shared_ui_warp.hlsl counts the scene under the
//   text the game's helper reports, and src/platform/windows/text_game_plane.h places the
//   plane from those counts in host code.
//
// So this file is written in what HLSL and C++ have in common, and a C++ reader supplies the
// few names the shader language has of its own (see text_game_plane.h). Each user keeps its own
// state and its own walk over its counts; the levels, the clearance, the conflict limits and
// the way the plane follows its goal are here.
//
// The rule. A level is a plane a whole number of source pixels in front of the screen, up to
// the scene's display bound, which is 4% of the width the bound is taken over. A sample of the
// scene is cleared by a plane two source pixels or more in front of it. The goal is the first
// level that leaves no more than a fifth of the text, and no more than a fiftieth of the
// picture, behind the scene. Text that appears takes its goal at once. While it stays, the
// plane follows the goal both ways: smoothed over the contract's time constant, no faster than
// the contract's slew, and never past the goal.
#ifndef SUNSHINE_TEXT_PLANE_RULE_HLSL
#define SUNSHINE_TEXT_PLANE_RULE_HLSL

#ifndef TEXT_PLANE_FUNCTION
#define TEXT_PLANE_FUNCTION
#endif

// The last level: the display bound itself. `bound_width` is the width the bound is 4% of, in
// source pixels; the integer ceiling keeps the level independent of division rounding, and the
// last level returns the bound exactly, also where that is a fraction of a source pixel.
TEXT_PLANE_FUNCTION uint TextPlaneLastLevel(uint bound_width) {
    return (bound_width + 24u) / 25u;
}

// The plane of a level, in source widths. `width` is the source width in pixels.
TEXT_PLANE_FUNCTION float TextPlaneLevel(uint index, uint last, uint width, float limit) {
    if (index == last) return limit;
    return min((float)index / (float)width, limit);
}

// How far in front of a scene sample a plane must be to clear it.
TEXT_PLANE_FUNCTION float TextPlaneClearance(uint width) {
    return 2.0f / (float)width;
}

// The first level that clears a sample which needs a plane at `desired`, the scene there plus
// the clearance. One past the last level means that no plane within the bound clears it.
TEXT_PLANE_FUNCTION uint TextPlaneFirstClearLevel(float desired, float limit, uint last, uint width) {
    if (desired <= 0.0f) return 0u;
    if (desired > limit) return last + 1u;
    uint index = min((uint)ceil(desired * (float)width), last);
    // The arithmetic estimate can straddle a level by one FP32 ULP. Compare against the actual
    // levels so that the counts keep the strict conflict predicate.
    if (index != 0u && desired <= TextPlaneLevel(index - 1u, last, width, limit)) --index;
    if (desired > TextPlaneLevel(index, last, width, limit)) ++index;
    return index;
}

// Whether a level leaves few enough samples in conflict: `bad` of the `covered` samples of the
// text, in a picture of `content` samples. The products stay below 2^32 for every size either
// user counts. Equality passes.
TEXT_PLANE_FUNCTION bool TextPlaneWithinBudget(uint bad, uint covered, uint content) {
    if (covered == 0u) return true;
    return bad * 5u <= covered && bad * 50u <= content;
}

// The longest time one observation may spend, in seconds: a gap counts as no more.
TEXT_PLANE_FUNCTION float TextPlaneLongestTick() {
    return (float)V2_SUBTITLE_PLANE_MAX_TICK_GAP_MS * 0.001f;
}

// The plane after `seconds` more of following `goal`.
TEXT_PLANE_FUNCTION float TextPlaneFollow(float applied, float goal, float seconds, uint width) {
    precise float tau = (float)V2_SUBTITLE_PLANE_SMOOTHING_TIME_CONSTANT_MS * 0.001f;
    precise float alpha = 1.0f - exp(-seconds / tau);
    precise float delta = goal - applied;
    precise float maximum_step = (float)V2_SUBTITLE_PLANE_SLEW_SOURCE_PIXELS_PER_SECOND *
        seconds / (float)width;
    precise float update = applied + clamp(delta * alpha, -maximum_step, maximum_step);
    return clamp(update, min(applied, goal), max(applied, goal));
}

#endif
