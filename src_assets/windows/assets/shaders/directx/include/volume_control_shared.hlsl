// Signed differences from center to the two ends of one chord, in per-eye U.
// A small depth step has one flat side even when it passes the magnitude gate.
// Fade such chords out without rejecting a smooth tilted surface on both sides.
float StereoVolumeChordSupport(float a, float b, float footprintExcursion) {
    float farDelta = max(abs(a), abs(b));
    float balance = min(abs(a), abs(b)) / max(farDelta, 1e-10f);
    return smoothstep(0.02f, 0.12f, balance) *
           (1.0f - smoothstep(0.0015f, 0.0032f, footprintExcursion));
}

// Both producers supply a signed per-eye correction and its supported UV budget.
// Above 100% consume only the remaining headroom. The cap holds at every setting.
float StereoVolumeCorrection(float request, float cap, uint percent) {
    float factor = float(min(percent, 350u)) * 0.01f;
    float delta = clamp(request, -cap, cap);
    if (percent <= 100u) return delta * factor;
    // Map 100..350% to 1..3x before the soft shoulder and local cap.
    float boost = 0.8f * (factor - 1.0f);
    float shoulder = min(0.10f, boost * 0.5f);
    float amount = abs(delta) / max(cap, 1e-10f) * (1.0f + boost);
    float t = saturate((amount - 1.0f + shoulder) / max(2.0f * shoulder, 1e-6f));
    return sign(delta) * cap * (min(amount, 1.0f + shoulder) - shoulder * t * t);
}
