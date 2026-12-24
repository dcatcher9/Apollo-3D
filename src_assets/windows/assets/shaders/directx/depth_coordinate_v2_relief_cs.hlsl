// Redistribute the high-Pop Volume correction before either disparity limiter.
// t0 holds the initial candidate. Guide channels are the linear request,
// canonical depth, surface/border support and remaining slope headroom.
#include "include/depth_constants.hlsl"
#include "include/depth_coordinate_v2.hlsl"
#include "include/volume_control_shared.hlsl"

Texture2D<float> Candidate : register(t0);
Texture2D<float4> Guide : register(t1);
RWTexture2D<float> Output : register(u0);

// Keep a bounded slope estimate from the same taps. A single depth step
// must not dominate the four-direction mean.
float3 ChordAdjustment(int2 cell, int2 offset, float center) {
    float support = min(Guide[cell - offset].z, Guide[cell + offset].z);
    float span = length(float2(offset)) * rcp(float(target_w));
    float left = center - Candidate[cell - offset];
    float right = center - Candidate[cell + offset];
    float excursion = max(abs(left), abs(right));
    float weight = saturate(4.0f * support) * (V2_INDEPENDENT_PAD ?
        StereoVolumeChordSupport(left, right, excursion) :
        (1.0f - smoothstep(0.0015f, 0.0032f, excursion)));
    float bend = 0.5f * (left + right);
    float tilt = 0.5f * abs(left - right);
    float budget = max(0.0f, 0.092f * span - tilt);
    float lift = min(4.0f * abs(bend), max(0.0f, budget - abs(bend)));
    float remove = min(abs(bend), max(0.0f, abs(bend) - budget));
    return float3(weight * sign(bend) * float2(lift, -remove), min(0.25f, excursion / span));
}

float SurfaceWeight(float4 guide) {
    return guide.z * smoothstep(-0.92f, -0.38f, guide.y);
}

float ReliefGoal(int2 cell, float4 guide, float center) {
    if (guide.z <= 0.0f) return 0.0f;
    int r = max(1, int(round(42.0f * float(min(target_w, target_h)) / 868.0f)));
    int k = max(1, int(round(0.70710678f * r)));
    float3 response = 0.25f * (
        ChordAdjustment(cell, int2(r, 0), center) + ChordAdjustment(cell, int2(0, r), center) +
        ChordAdjustment(cell, int2(k, k), center) + ChordAdjustment(cell, int2(k, -k), center));
    // A gentler response preserves differences between small bends instead
    // of driving nearly every nonzero request into the local clamp.
    float request = 1.24f * response.x * guide.w + response.y;
    float middle = smoothstep(-0.18f, 0.22f, guide.y);
    float nearLift = smoothstep(0.48f, 0.80f, guide.y);
    // Allow broader bends on the compressed side of the camera range.
    // Use unshifted depth so Closer cannot change the local shape.
    float shoulder = smoothstep(-0.24f, -0.14f, guide.y);
    float fade = 1.0f - smoothstep(-0.125f, 0.0f, guide.y);
    float cap = 0.00040f + 0.00025f * middle + 0.00022f * nearLift
              + (0.000335f + 0.000050f * shoulder) * fade;
    // Prefer the existing response where there is already substantial
    // variation. Both paths require real bend and the same valid support.
    float baseCap = 0.00040f + 0.00030f * middle + 0.00022f * nearLift;
    float baseGoal = clamp(16.0f * response.x * guide.w + response.y, -baseCap, baseCap);
    float gentle = 1.0f - smoothstep(0.08f, 0.14f, response.z);
    float foreground = smoothstep(0.0f, 0.48f, guide.y) * (1.0f - smoothstep(0.75f, 1.20f, guide.y));
    float blend = gentle * (1.0f - 0.90f * foreground);
    return SurfaceWeight(guide) * lerp(baseGoal, clamp(request, -cap, cap), blend);
}

// One group covers 32x32 destinations. The grid has pitch four and a twelve-node
// halo: four nearest-neighbor iterations followed by eight nodes of filter support.
// The halo makes adjacent groups independent, including partially filled groups.
groupshared float2 grid[32][32];  // correction, initial candidate
groupshared float2 dual[32][32];

[numthreads(32, 32, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 tid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    // Indirect dispatches reuse the map's 16-cell grid and skip surplus whole groups.
    if (gid.x * 32u >= target_w || gid.y * 32u >= target_h) return;
    int2 origin = int2(gid.xy) * 32 - 48;
    int2 cell = origin + int2(tid.xy) * 4;
    // D3D texture loads outside the field return zero, including guide confidence.
    float4 guide = Guide[cell];
    float initial = Candidate[cell];
    float goal = ReliefGoal(cell, guide, initial);
    float base = initial - (V2_INDEPENDENT_PAD ? V2VolumeReferenceGain() * guide.y : guide.x);
    float limitU = V2VolumeLimit();
    float bound = guide.z * limitU;
    bool active = SurfaceWeight(guide) > 0.0f && abs(base) < (limitU + 0.000001f);
    int x = int(tid.x), y = int(tid.y);
    grid[y][x] = float2(active ? clamp(goal, -bound - base, bound - base) : 0.0f, initial);
    GroupMemoryBarrierWithGroupSync();

    // Project the combined slope and return its divergence to the correction.
    // Never let a neighboring node move an unsupported or display-clipped cell.
    float2 previous = 0.0f, extrapolated = 0.0f;
    [loop] for (int j = 0; j < 4; ++j) {
        float2 h = grid[y][min(x + 1, 31)] - grid[y][x];
        float2 v = grid[min(y + 1, 31)][x] - grid[y][x];
        float2 slope = float2(h.y, v.y);
        float limit = max(0.025f * (4.0f / float(target_w)), 0.25f * length(slope));
        float2 u = extrapolated + 0.124f * (slope + float2(h.x, v.x));
        float2 projected = u * saturate(1.0f - 0.124f * limit / max(1e-10f, length(u))) *
            (1.0f - smoothstep(0.0016f, 0.0032f, length(slope)));
        extrapolated = projected + (projected - previous) * (float(j) / (3.0f + float(j)));
        previous = projected;
        dual[y][x] = extrapolated;
        GroupMemoryBarrierWithGroupSync();
        float divergence = extrapolated.x - dual[y][max(x - 1, 0)].x +
                           extrapolated.y - dual[max(y - 1, 0)][x].y;
        grid[y][x] = float2(active ? clamp(goal + divergence, -bound - base, bound - base) : 0.0f, initial);
        GroupMemoryBarrierWithGroupSync();
    }

    if (id.x >= target_w || id.y >= target_h) return;
    int2 p = int2(id.xy);
    float4 g = Guide[p];
    float d = Candidate[p];
    float reference = V2_INDEPENDENT_PAD ? V2VolumeReferenceGain() * g.y : g.x;
    float fallback = V2_INDEPENDENT_PAD ? V2BoundDisplayParallax(g.x) : d;
    if (g.z <= 0.0f || abs(d - reference) > (limitU + 0.000001f)) {
        Output[p] = fallback;
        return;
    }
    float sum = 0.0f, norm = 0.0f;
    int2 anchor = int2(tid.xy >> 2) + 12;
    [loop] for (int row = -7; row <= 8; ++row) {
        [unroll] for (int col = -7; col <= 8; ++col) {
            int2 t = anchor + int2(col, row);
            float2 distanceUV = float2(t * 4 + origin - p) / 32.0f;
            float2 sampleValue = grid[t.y][t.x];
            float weight = saturate(1.0f - dot(distanceUV, distanceUV));
            // Reuse the same depth-gated neighborhood to soften initial slopes
            // as the projected correction adds broad curvature.
            weight *= weight * (3.0f - 2.0f * weight);
            float delta = sampleValue.y - d;
            float correction = sampleValue.x + 0.53f * delta;
            sum += weight * correction * (1.0f - smoothstep(0.0007f, 0.002f, abs(delta)));
            norm += weight;
        }
    }
    int2 a = int2(4, 0), b = int2(1, 0);
    float fine = lerp(
        0.25f * (Candidate[p+a] + Candidate[p-a] + Candidate[p+a.yx] + Candidate[p-a.yx]) - d,
        0.25f * (Candidate[p+b] + Candidate[p-b] + Candidate[p+b.yx] + Candidate[p-b.yx]) - d, 0.4f);
    float smoothDetail = smoothstep(-0.92f, -0.38f, g.y) * 0.76f *
        clamp(fine, -0.00008f, 0.00008f) * (1.0f - smoothstep(0.0002f, 0.0005f, abs(fine)));
    // Let the whole high-Pop range participate, independently of window gain.
    // Preserve a nonzero response to the last part of the pad travel.
    float t = saturate(V2_VOLUME_WEIGHT - 1.0f);
    float mix = t * t * (2.0f - t);
    float next = d + mix * g.z * (1.62f * (sum / norm) + smoothDetail);
    float cap = limitU * g.z;
    if (V2_INDEPENDENT_PAD) {
        next = g.x + StereoVolumeCorrection(next - reference, cap, v2_joint_plane_reserved2 - 1u);
    }
    float result = V2BoundDisplayParallax(clamp(next, g.x - cap, g.x + cap));
    Output[p] = V2Finite(result) ? result : fallback;
}
