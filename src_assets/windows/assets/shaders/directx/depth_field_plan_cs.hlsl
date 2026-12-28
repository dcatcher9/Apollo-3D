// Small bookkeeping around the passes.
//
//   dispatch_main   the sizes of all passes for a picture whose fate only the GPU knows: none while
//                   the last depth goes on; the passes after the depth also where only the setting
//                   has changed
//   begin_main      the sizes of the passes that only run where a scene begins
//   done_main       closes a picture: remembers the setting it was made with
#include "include/depth_field.hlsl"

StructuredBuffer<uint4> Sizes : register(t0);               // x, y, 1: also after a change of the setting 2: where a scene begins
RWByteAddressBuffer Dispatches : register(u0);
RWByteAddressBuffer Decision : register(u1);                // the near-identical decision; one group: a new depth
RWByteAddressBuffer Kept : register(u2);                    // its twin; one group: the last depth goes on
RWStructuredBuffer<DepthFieldState> State : register(u3);
RWStructuredBuffer<uint> Nearest : register(u4);

static const uint ONE_GROUP_OFFSET = 80u;                   // near_identical_gpu_infer_one_byte_offset

static const uint ALSO_NEW_SETTING = 1u;
static const uint WHERE_A_SCENE_BEGINS = 2u;

[numthreads(64, 1, 1)]
void dispatch_main(uint3 id : SV_DispatchThreadID) {
    uint4 step = Sizes[id.x];
    if (step.z == WHERE_A_SCENE_BEGINS) return;
    bool new_depth = Decision.Load(ONE_GROUP_OFFSET) != 0u;
    bool new_setting = mode != 0u && Kept.Load(ONE_GROUP_OFFSET) != 0u;
    bool run = new_depth || (step.z == ALSO_NEW_SETTING && new_setting);
    Dispatches.Store3(12u * id.x, run ? uint3(step.xy, 1u) : 0u);
}

[numthreads(64, 1, 1)]
void begin_main(uint3 id : SV_DispatchThreadID) {
    uint4 step = Sizes[id.x];
    if (step.z != WHERE_A_SCENE_BEGINS) return;
    Dispatches.Store3(12u * id.x, DepthFieldStartsAnew(State[0]) ? uint3(step.xy, 1u) : 0u);
}

[numthreads(1, 1, 1)]
void done_main() {
    State[0].restart = 0u;
    State[0].in_front = in_front;
    State[0].behind = behind;
    State[0].window = window;
    Nearest[0] = 0u;
}
