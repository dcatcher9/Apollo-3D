// Production Host adapter. The pin band itself is the exact shared Game 3D pass.
// Original source/Base/SCP/SCT/matte operands remain unchanged. No RGB fill.
#define HOST_SBS_BASE_ONLY 1
#include "sbs_reprojection_v2_live_ps.hlsl"
#undef HOST_SBS_BASE_ONLY
#include "include/host_sbs_shared_text_matte.hlsl"

cbuffer SharedPinGeometry : register(b6) {
    uint4 PinSourceShape; // full width, full height, native band top, native band height
};
Texture2D<float> SharedPinWeights : register(t12);
Texture2D<float> SharedPinField : register(t13);
Texture2D<uint> SharedPinRows : register(t14);
RWTexture2D<float> SunshineHostFinalStore : register(u0);
RWTexture2D<float> SharedPinWeightStore : register(u1);
RWTexture2D<uint> SharedPinRowStore : register(u2);

// Per-draw preparation: initialize args at byte 0, row-pin args at byte 16, and
// {pin selected, subtitle authorized, Base warp authorized, reserved zero} at byte 32. The pin
// is selected exactly when the subtitle is authorized, so the first two words are equal.
// The owner unbinds u3 before indirect execution, then binds the same allocation at t8.
ByteAddressBuffer SharedPinPreparation : register(t8);
RWByteAddressBuffer SharedPinPreparationStore : register(u3);
groupshared uint SharedPinGroupWarpAuthorized;

[numthreads(1,1,1)]
void prepare_main(uint3 id : SV_DispatchThreadID) {
    if (any(id != 0u)) return;
    uint bytes; SharedPinPreparationStore.GetDimensions(bytes);
    if (bytes != 48u) return;
    uint warp_authorized = WarpAuthorized() ? 1u : 0u;
    uint2 source_size; float plane;
    uint subtitle_authorized = SubtitleRenderAuthorized(source_size, plane) &&
        all(source_size == PinSourceShape.xy) ? 1u : 0u;
    // The initializer tests each glyph once. The pin grid covers the stacked eye rows.
    SharedPinPreparationStore.Store4(0u,
        uint4((PinSourceShape.x + 15u) / 16u, (PinSourceShape.w + 15u) / 16u,
              subtitle_authorized, 0u));
    SharedPinPreparationStore.Store4(16u,
        uint4(2u * PinSourceShape.w, 1u, subtitle_authorized, 0u));
    SharedPinPreparationStore.Store4(32u,
        uint4(subtitle_authorized, subtitle_authorized, warp_authorized, 0u));
    // The owner has cleared every row. The header after the last row says whether the pin is
    // selected: without it, and on empty rows, the draw is the exact ordinary Base inverse.
    SharedPinRowStore[uint2(0u,PinSourceShape.w)] = subtitle_authorized;
}


// The scene field of one eye (0 left, 1 right) from the eye-specific limiter's store, whose rows
// are the left eye's and then the right eye's. Eye 2, or a draw without that store, reads Base.
float SharedSceneFieldLoad(int2 texel, int row_offset, bool eye_field) {
    if (eye_field) return EyeParallax.Load(int3(texel.x, texel.y + row_offset, 0));
    return BaseParallax.Load(int3(texel, 0));
}
float SharedNativeBaseSample(float2 uv, uint eye) {
    // Building a second sampled field needs FP32 coefficients: hardware bilinear's
    // quantized fractions can make a source 0.5-pixel slope become >0.5 on this grid.
    uint2 size;BaseParallax.GetDimensions(size.x,size.y);
    uint2 eye_size;EyeParallax.GetDimensions(eye_size.x,eye_size.y);
    bool eye_field=eye<2u&&eye_size.y>=2u;
    if(eye_field)size=uint2(eye_size.x,eye_size.y/2u);
    int row_offset=eye_field?(int)(eye*size.y):0;
    float2 position=saturate(uv)*float2(size)-0.5f;
    int2 low=int2(floor(position)),last=int2(size)-1;float2 fraction=position-float2(low);
    float a=SharedSceneFieldLoad(clamp(low,int2(0,0),last),row_offset,eye_field);
    float b=SharedSceneFieldLoad(clamp(low+int2(1,0),int2(0,0),last),row_offset,eye_field);
    float c=SharedSceneFieldLoad(clamp(low+int2(0,1),int2(0,0),last),row_offset,eye_field);
    float d=SharedSceneFieldLoad(clamp(low+int2(1,1),int2(0,0),last),row_offset,eye_field);
    return lerp(lerp(a,b,fraction.x),lerp(c,d,fraction.x),fraction.y);
}
float SharedOriginalParallax(float2 uv, uint eye) {
    // Preparation and initialization share immutable draw operands. Pixel shaders still
    // evaluate their independent live authorization.
    if (video_roi_active == 0.0f) return SharedNativeBaseSample(uv, eye);
    uint2 field_size; BaseParallax.GetDimensions(field_size.x, field_size.y);
    if (!VideoRoiRectValid() || !VideoRoiContentValid(field_size)) return 0.0f;
    float2 extent = video_roi_source_uv.zw - video_roi_source_uv.xy;
    uint2 content_extent = video_roi_tensor_content_rect.zw - video_roi_tensor_content_rect.xy;
    float2 content_min = float2(video_roi_tensor_content_rect.xy) / float2(field_size);
    float2 content_max = float2(video_roi_tensor_content_rect.zw) / float2(field_size);
    float2 scale = (content_max - content_min) / extent;
    float2 bias = content_min - video_roi_source_uv.xy * scale;
    float projected_y = clamp(uv.y, video_roi_source_uv.y, video_roi_source_uv.w);
    float budget_per_v = V2_MAX_VERTICAL_SHEAR * (extent.x / extent.y) *
        ((float)content_extent.y / (float)content_extent.x);
    float projected_x=clamp(uv.x,video_roi_source_uv.x,video_roi_source_uv.z);
    float collar=VIDEO_ROI_MAX_HORIZONTAL_SLOPE*abs(uv.x-projected_x)+budget_per_v*abs(uv.y-projected_y);
    float p=extent.x*SharedNativeBaseSample(float2(projected_x*scale.x+bias.x,projected_y*scale.y+bias.y),eye);
    float magnitude=abs(p);
    if(collar<magnitude){float retained=magnitude-collar;return p<0.0f?-retained:retained;}
    return 0.0f;
}

groupshared uint SharedPinGroupAuthorized;
groupshared uint SharedPinGroupTextAuthorized;
[numthreads(16,16,1)]
void initialize_main(uint3 id : SV_DispatchThreadID, uint3 lane : SV_GroupThreadID) {
    if (all(lane.xy == 0u)) {
        uint4 prepared = SharedPinPreparation.Load4(32u);
        bool valid = all(prepared.xyz <= 1u) && prepared.w == 0u;
        SharedPinGroupTextAuthorized = valid && prepared.x == 1u ? 1u : 0u;
        SharedPinGroupWarpAuthorized = valid && prepared.z == 1u ? 1u : 0u;
        SharedPinGroupAuthorized = valid && prepared.y == 1u &&
            SharedPinGroupTextAuthorized != 0u && SharedPinGroupWarpAuthorized != 0u ? 1u : 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    if (id.x >= PinSourceShape.x) return;
    if (id.y >= PinSourceShape.w) return;
    uint band_row = id.y;
    // One owned per-draw header avoids repeating the long immutable authorization check in the PS.
    if (all(id.xy == 0u)) SharedPinRowStore[uint2(0u,PinSourceShape.w)] = SharedPinGroupTextAuthorized;
    uint2 pixel = uint2(id.x, band_row + PinSourceShape.z);
    float weight = SharedPinGroupAuthorized != 0u && TextMatteContributor(int2(pixel)) ? 1.0f : 0.0f;
    SharedPinWeightStore[id.xy] = weight;
    if (weight > 0.0f) InterlockedOr(SharedPinRowStore[uint2(0u,band_row)], 1u);
    // Only the diagnostic layout publishes both copies and all unpinned scene samples.
    uint w,h; SharedPinWeightStore.GetDimensions(w,h);
    if (h == PinSourceShape.w) return;
    float2 uv = (float2(pixel) + 0.5f) / float2(PinSourceShape.xy);
    uint2 right = id.xy + uint2(0u, PinSourceShape.w);
    SunshineHostFinalStore[id.xy] = SharedPinGroupWarpAuthorized != 0u ? SharedOriginalParallax(uv, 0u) : 0.0f;
    SunshineHostFinalStore[right] = SharedPinGroupWarpAuthorized != 0u ? SharedOriginalParallax(uv, 1u) : 0.0f;
    SharedPinWeightStore[right] = weight;
}

#define BUFFER_WIDTH PinSourceShape.x
#define BUFFER_HEIGHT PinSourceShape.w
// Both eyes use the same current glyph witness.
#define SUNSHINE_UI_PIN_FIELD_ROWS (2u * PinSourceShape.w)
static const uint Sunshine_SourceAlphaUI = 1u;
float SunshineUIPinWeight(uint x, uint y) { return SharedPinWeights.Load(int3(x,y % BUFFER_HEIGHT,0)); }
float SunshineUIPlaneParallax() {
    return asfloat(SubtitleCondition[5u]) * ((float)subtitle_render_source.z / (float)PinSourceShape.x);
}
#include "include/ui_pin_band_shared.hlsl"

// One group owns a complete row of one eye. Neighboring lanes load and update
// neighboring texels. Packed occupancy selects the nearest binary anchor.
#define HOST_PIN_LANES 128u
// One bit per texel at the D3D11 texture width limit.
#define HOST_PIN_WORDS 512u
groupshared uint HostPinPacked[HOST_PIN_WORDS];
groupshared uint HostPinPresence[HOST_PIN_WORDS / 32u];
groupshared int2 HostPinNeighbors[HOST_PIN_WORDS];

int HostPinLeftWord(uint block, uint bit) {
    uint before = HostPinPresence[block] & ((1u << bit) - 1u);
    if (before != 0u) return int(block * 32u) + firstbithigh(before);
    [loop] for (int prior = int(block) - 1; prior >= 0; --prior) {
        before = HostPinPresence[uint(prior)];
        if (before != 0u) return prior * 32 + firstbithigh(before);
    }
    return -1;
}

int HostPinRightWord(uint block, uint bit, uint blocks) {
    uint after = HostPinPresence[block] & (~1u << bit);
    if (after != 0u) return int(block * 32u) + firstbitlow(after);
    [loop] for (uint next = block + 1u; next < blocks; ++next) {
        after = HostPinPresence[next];
        if (after != 0u) return int(next * 32u) + firstbitlow(after);
    }
    return -1;
}

[numthreads(HOST_PIN_LANES, 1, 1)]
void HostBinaryPinCS(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint row = group.x;
    uint width = BUFFER_WIDTH;
    if (row >= SUNSHINE_UI_PIN_FIELD_ROWS || width == 0u || width > HOST_PIN_WORDS * 32u) return;
    uint band_row = row % BUFFER_HEIGHT;
    uint weight_width, weight_height; SharedPinWeights.GetDimensions(weight_width,weight_height);
    bool sparse = weight_height == BUFFER_HEIGHT;
    if (SharedPinRows.Load(int3(0, band_row, 0)) == 0u) {
        // A fractional sample touching a marked row also needs the adjacent unpinned row.
        // Never cross the eye boundary or interpret the trailing authorization word as a row.
        if (!sparse || ((band_row == 0u || SharedPinRows.Load(int3(0, band_row-1u, 0)) == 0u) &&
            (band_row+1u >= BUFFER_HEIGHT || SharedPinRows.Load(int3(0, band_row+1u, 0)) == 0u))) return;
        [loop] for (uint i = lane; i < width; i += HOST_PIN_LANES) {
            float2 uv = (float2(i, band_row + PinSourceShape.z) + 0.5f) / float2(PinSourceShape.xy);
            SunshineHostFinalStore[uint2(i,row)] = SharedOriginalParallax(uv, row / BUFFER_HEIGHT);
        }
        return;
    }

    uint words = (width + 31u) / 32u;
    uint blocks = (words + 31u) / 32u;
    for (uint clear_word = lane; clear_word < words; clear_word += HOST_PIN_LANES) HostPinPacked[clear_word] = 0u;
    if (lane < blocks) HostPinPresence[lane] = 0u;
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint sample = lane; sample < width; sample += HOST_PIN_LANES) {
        if (SunshineUIPinWeight(sample, row) >= 1.0f) InterlockedOr(HostPinPacked[sample / 32u], 1u << (sample % 32u));
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint mask_word = lane; mask_word < words; mask_word += HOST_PIN_LANES) {
        if (HostPinPacked[mask_word] != 0u) InterlockedOr(HostPinPresence[mask_word / 32u], 1u << (mask_word % 32u));
    }
    GroupMemoryBarrierWithGroupSync();
    uint occupied = 0u;
    [loop] for (uint block = 0u; block < blocks; ++block) occupied |= HostPinPresence[block];
    if (occupied == 0u) return;

    for (uint neighbor_word = lane; neighbor_word < words; neighbor_word += HOST_PIN_LANES) {
        uint block = neighbor_word / 32u, bit = neighbor_word % 32u;
        int left = HostPinLeftWord(block, bit), right = HostPinRightWord(block, bit, blocks);
        uint left_bits = HostPinPacked[uint(max(left, 0))], right_bits = HostPinPacked[uint(max(right, 0))];
        HostPinNeighbors[neighbor_word] = int2(left < 0 ? -int(width) : left * 32 + firstbithigh(left_bits),
            right < 0 ? 2 * int(width) : right * 32 + firstbitlow(right_bits));
    }
    GroupMemoryBarrierWithGroupSync();

    float plane = SunshineUIPlaneParallax();
    [loop] for (uint x = lane; x < width; x += HOST_PIN_LANES) {
        uint word = x / 32u, bit = x % 32u;
        uint packed = HostPinPacked[word];
        uint at_or_left = packed & (~0u >> (31u - bit)), at_or_right = packed >> bit;
        int2 remote = HostPinNeighbors[word];
        int left = at_or_left != 0u ? int(word * 32u) + firstbithigh(at_or_left) : remote.x;
        int right = at_or_right != 0u ? int(x) + firstbitlow(at_or_right) : remote.y;
        uint distance = uint(max(min(int(x) - left, right - int(x)) - 1, 0));
        uint2 at = uint2(x, row);
        float2 uv = (float2(x, band_row + PinSourceShape.z) + 0.5f) / float2(PinSourceShape.xy);
        float original;
        [branch] if (sparse) original = SharedOriginalParallax(uv, row / BUFFER_HEIGHT);
        else original = SunshineHostFinalStore[at];
        float pinned = SunshineUIPinClamp(original, plane, 0.0f, distance);
        if (sparse || asuint(pinned) != asuint(original)) SunshineHostFinalStore[at] = pinned;
    }
}

bool SharedPinRowContributes(float source_v) {
    float y = saturate(source_v) * (float)PinSourceShape.y - 0.5f;
    int low = (int)floor(y); float fraction = y - (float)low;
    int first = (int)PinSourceShape.z, end = first + (int)PinSourceShape.w;
    int a = clamp(low, 0, (int)PinSourceShape.y - 1);
    int b = clamp(low + 1, 0, (int)PinSourceShape.y - 1);
    if (1.0f-fraction > 0.0f && a >= first && a < end && SharedPinRows.Load(int3(0,a-first,0)) != 0u) return true;
    return fraction > 0.0f && b >= first && b < end && SharedPinRows.Load(int3(0,b-first,0)) != 0u;
}
float2 SharedPinSourceUV(float2 destination_uv, float eye_sign) {
    // The authorized state remains a draw-time gate as well as a preparation gate.
    if (!WarpAuthorized()) return destination_uv;
    if (SharedPinRows.Load(int3(0,PinSourceShape.w,0)) == 0u) return ReprojectIfAuthorized(destination_uv,eye_sign);
    // Empty rows and missing/stale/revoked masks retain the exact ordinary inverse.
    if (!SharedPinRowContributes(destination_uv.y)) return ReprojectIfAuthorized(destination_uv,eye_sign);
    float x = destination_uv.x;
    // This eye's rows of the field plane. The clamp is the sampler's edge clamp on one eye's band.
    float band_rows = (float)PinSourceShape.w;
    float band_row = clamp(destination_uv.y * (float)PinSourceShape.y - (float)PinSourceShape.z, 0.5f, band_rows - 0.5f);
    float v = (band_row + (eye_sign > 0.0f ? band_rows : 0.0f)) / (2.0f * band_rows);
    [loop] for (int iteration=0; iteration<11; ++iteration) {
        float next = destination_uv.x + eye_sign * SharedPinField.SampleLevel(LinearSampler,float2(x,v),0);
        bool settled = asuint(next) == asuint(x); x = next; if (settled) break;
    }
    return float2(x,destination_uv.y);
}
float4 shared_pin_main_ps(PS_INPUT input) : SV_TARGET {
    float2 uv; float eye_sign;
    if (!PackedToSource(input.TexCoord,uv,eye_sign)) return 0.0f;
    float native_y=uv.y*(float)PinSourceShape.y-0.5f;
    if (native_y <= (float)PinSourceShape.z-1.0f || native_y >= (float)(PinSourceShape.z+PinSourceShape.w))
        return BackgroundOriginalSample(ReprojectIfAuthorized(uv,eye_sign));
    // Missing selected authority retains only the canonical ordinary inverse.
    if (SharedPinRows.Load(int3(0,PinSourceShape.w,0)) == 0u)
        return BackgroundOriginalSample(ReprojectIfAuthorized(uv,eye_sign));
    return BackgroundOriginalSample(SharedPinSourceUV(uv,eye_sign));
}
float4 shared_pin_mapping_ps(PS_INPUT input) : SV_TARGET {
    float2 uv; float eye_sign;
    if (!PackedToSource(input.TexCoord,uv,eye_sign)) return float4(-1,-1,0,0);
    float2 source_uv = SharedPinSourceUV(uv,eye_sign);
    return float4(source_uv,SharedPinRowContributes(uv.y)?1.0f:0.0f,1.0f);
}
float4 shared_pin_boundary_ps(PS_INPUT input) : SV_TARGET {
    float2 uv; float eye_sign;
    if (!PackedToSource(input.TexCoord,uv,eye_sign)) return float4(0.0f,0.0f,0.0f,1.0f);
    float2 source_uv = SharedPinSourceUV(uv,eye_sign);
    return float4(source_uv.x < 0.0f || source_uv.x > 1.0f ? 1.0f : 0.0f,0.0f,0.0f,1.0f);
}
float4 shared_pin_coverage_ps(PS_INPUT input) : SV_TARGET {
    float2 uv; float eye_sign;
    if (!PackedToSource(input.TexCoord,uv,eye_sign)) return 0.0f;
    uint2 source_size; float plane;
    if (!SubtitleRenderAuthorized(source_size,plane)) return 0.0f;
    float2 ui_uv=float2(uv.x+eye_sign*plane,uv.y);
    float2 position=saturate(ui_uv)*float2(source_size)-0.5f;
    int2 low=int2(floor(position));float2 fraction=position-float2(low);
    float coverage=0.0f;bool any_marked=false,all_marked=true;
    [unroll]for(int y=0;y<2;++y)[unroll]for(int x=0;x<2;++x) {
        float weight=(x==0?1.0f-fraction.x:fraction.x)*(y==0?1.0f-fraction.y:fraction.y);
        if(weight<=0.0f)continue;
        if(TextMatteContributor(clamp(low+int2(x,y),int2(0,0),int2(source_size)-1))) {coverage+=weight;any_marked=true;}
        else all_marked=false;
    }
    return float4(coverage,any_marked&&all_marked?1.0f:0.0f,0.0f,1.0f);
}
