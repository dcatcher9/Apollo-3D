// Continuous Host mean zero and robust depth amplitude. Only authenticated infer
// publication observes the controller. Pad remaps do not advance its clock.

StructuredBuffer<float4> FrameStats : register(t0);
StructuredBuffer<float4> DepthHealthState : register(t1);
// Publish the mixed ABI as integer words. A floating typed UAV store may flush small mode
// tokens even after integer local computation; numeric camera words use explicit bit casts.
RWStructuredBuffer<uint4> V2State : register(u0);

#include "include/depth_coordinate_v2_state_resolve_common.hlsl"

[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    ResolveDepthCoordinateV2State();
}

// A horizontal edit can change the minimum divisor even on a paused
// picture. Reuse the owner's quantiles without observing it a second time.
[numthreads(1, 1, 1)]
void pad_main(uint3 id : SV_DispatchThreadID) {
    if (!V2JointPlaneConstantsValid() || V2_PREVIOUS_GAIN <= 0.0f) return;
    float4 active = asfloat(V2State[0]);
    float4 control = asfloat(V2State[1]);
    uint4 mapping = V2State[2];
    V2AdaptiveCameraState camera;
    camera.clock = V2State[3];
    camera.target = V2State[4];
    camera.seed_times = V2State[5];
    camera.seed_values = V2State[6];
    if (!V2CameraStateWithAdaptiveStateValid(active, control, mapping, camera)) return;
    if (V2_STATE_FRAME_VALID(control) != 1.0f) {
        if (camera.seed_values.z == 0u)
            camera.seed_values.z = asuint(V2DepthFloorRatio(V2_PREVIOUS_GAIN));
        StoreCameraState(active, control, mapping, camera);
        return;
    }
    float4 tail = FrameStats[V2_FRAME_STATS_VECTOR_PERCENTILE_LOW];
    precise float span = 0.5f * (V2_FRAME_STATS_PERCENTILE_HIGH(tail) - V2_FRAME_STATS_PERCENTILE_LOW(tail));
    if (V2_FRAME_STATS_PERCENTILE_VALID(tail) != 1.0f || !V2Finite(span) || span < 0.0f) return;
    float target = max(span, V2DepthFloor(v2_requested_gain));
    if (target == max(span, V2DepthFloor(V2_PREVIOUS_GAIN))) return;
    precise float inverse = 1.0f / target;
    V2_STATE_INVERSE_SCALE(active) = inverse;
    camera.target.yz = asuint(float2(inverse, target));
    V2_STATE_CALIBRATION_REVISION(control) = asfloat(
        IncrementExactCounter(asuint(V2_STATE_CALIBRATION_REVISION(control))));
    StoreCameraState(active, control, mapping, camera);
}
