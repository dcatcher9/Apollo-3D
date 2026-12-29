#ifndef SBS_REPROJECTION_V2_COMMON_HLSL
#define SBS_REPROJECTION_V2_COMMON_HLSL

// Which place of the source does one eye show at an output pixel? Shared by the live, P010, Focus
// and Dump 3D pixel shaders and by the letter passes: the bindings (t0-t2, t14, t15, s0, b2), the
// region helpers, SourcePlace() and main_ps. The includer declares nothing first.
//
// Sideways a point of the source goes to out(x) = x - eye_sign * shift(x), eye_sign -1 for the left
// eye and +1 for the right one. Where a near thing covers the background the shift's slope is just one:
// all of that background goes to one single place, so the picture jumps from the thing straight to
// what is still seen beside it. Everywhere else the slope is below one, and every output place has
// one origin. Up and down one field names, for both eyes alike, the row that is shown at that origin.

Texture2D<float4> SourceColor : register(t0);
Texture2D<float> BaseParallax : register(t1);  // the scene's shift for one eye, without either eye's own part
#include "include/depth_coordinate_v2_contract.generated.hlsl"
StructuredBuffer<DepthFieldState> ParallaxState : register(t2);
Texture2D<float> ShownRows : register(t14);    // (row shown - row) / height, on every 4th cell of the picture
Texture2D<float> EyeShifts : register(t15);    // cells of the whole field, left eye above the right one
SamplerState LinearSampler : register(s0);

cbuffer HostSbsV2Geometry : register(b2) {
    float content_scale_x;
    float content_scale_y;
    float video_roi_active;
    float geometry_reserved;
    float4 video_roi_source_uv;
    uint4 video_roi_tensor_content_rect;
};

#include "include/host_sbs_letters.hlsl"

struct PS_INPUT {
    float4 Pos : SV_POSITION;
    float2 TexCoord : TEXCOORD0;
};

// An unbound or unfinished state reads as zero and leaves the picture flat.
bool WarpAuthorized() {
    uint2 seal = uint2(ParallaxState[0].tag, ParallaxState[0].authorised);
    return all(seal == V2_CONTRACT_TAG) && geometry_reserved == 0.0f &&
        (video_roi_active == 0.0f || video_roi_active == 1.0f);
}

bool VideoRoiRectValid() {
    return all(!isnan(video_roi_source_uv)) && all(!isinf(video_roi_source_uv)) &&
        video_roi_source_uv.x >= 0.0f && video_roi_source_uv.y >= 0.0f &&
        video_roi_source_uv.z <= 1.0f && video_roi_source_uv.w <= 1.0f &&
        video_roi_source_uv.z > video_roi_source_uv.x &&
        video_roi_source_uv.w > video_roi_source_uv.y;
}

bool VideoRoiContentValid(uint2 depth_size) {
    return video_roi_tensor_content_rect.x < video_roi_tensor_content_rect.z &&
        video_roi_tensor_content_rect.y < video_roi_tensor_content_rect.w &&
        video_roi_tensor_content_rect.z <= depth_size.x &&
        video_roi_tensor_content_rect.w <= depth_size.y;
}

bool ContentToSourceUV(float2 output_uv, out float2 source_uv) {
    float2 scale = max(float2(content_scale_x, content_scale_y), float2(1e-6f, 1e-6f));
    float2 lo = 0.5f * (float2(1.0f, 1.0f) - scale);
    float2 hi = lo + scale;
    if (any(output_uv < lo) || any(output_uv > hi)) {
        source_uv = float2(0.0f, 0.0f);
        return false;
    }
    source_uv = saturate((output_uv - lo) / scale);
    return true;
}

bool PackedToSource(float2 packed_uv, out float2 source_uv, out float eye_sign) {
    bool right_eye = packed_uv.x > 0.5f;
    eye_sign = right_eye ? 1.0f : -1.0f;
    float2 eye_uv = packed_uv;
    eye_uv.x = right_eye ? (packed_uv.x - 0.5f) * 2.0f : packed_uv.x * 2.0f;
    return ContentToSourceUV(eye_uv, source_uv);
}

// The picture that was analysed: all of the source, or a video inside it.
struct AnalysedPicture {
    float4 area;      // left, top, right, bottom in the source, 0..1
    uint4 content;    // its cells inside the field: left, top, right, bottom
    uint2 field;      // cells of the whole field
    uint2 row_grid;   // points of ShownRows
};

bool FindPicture(out AnalysedPicture picture) {
    uint both_eyes;
    EyeShifts.GetDimensions(picture.field.x, both_eyes);
    ShownRows.GetDimensions(picture.row_grid.x, picture.row_grid.y);
    picture.field.y = both_eyes / 2u;
    picture.area = float4(0.0f, 0.0f, 1.0f, 1.0f);
    picture.content = uint4(0u, 0u, picture.field);
    bool valid = true;
    if (video_roi_active != 0.0f) {
        picture.area = video_roi_source_uv;
        picture.content = video_roi_tensor_content_rect;
        valid = VideoRoiRectValid() && VideoRoiContentValid(picture.field);
    }
    uint2 cells = picture.content.zw - picture.content.xy;
    return valid && all(cells >= 2u) && all(picture.row_grid == (cells + 3u) / 4u);
}

// The shift at `part` between two rows: evenly in between, but the closer row alone from twice the
// step on. depth_field_eyes_cs.hlsl chooses between the rows of the depth in the same way.
float2 BetweenRows(float2 upper, float2 lower, float part, float width) {
    float2 closer = saturate(abs(lower - upper) * width / V2_ROW_STEP_CELLS - 1.0f);
    return lerp(upper, lower, lerp(part, round(part), closer));
}

// Walks to the cell that the output place comes from. Within one cell the shift is a straight line,
// so the origin follows exactly; a guess outside its cell narrows the bracket, and from the fifth
// read on the bracket is halved. The last read has to find it down to about a cell: twice the shift
// limit takes one read more. `place` is 0..1 over the analysed picture.
//
// Between two rows of the field the shift runs evenly. Where they lie far apart, right above a tip
// for instance, there is nothing half way between them, and the closer row alone counts. At the ends
// of such a step a few places have more than one origin; the walk finds one of them.
//
// The page beside a video follows the video's edge and returns to its own place no faster than the
// picture's own shifts may change; a whole picture simply continues its edge.
float OriginAcross(float2 place, float eye_sign, AnalysedPicture picture) {
    float2 cells = (float2)(picture.content.zw - picture.content.xy);
    bool page = video_roi_active != 0.0f;
    float2 beyond = max(max(-place, place - 1.0f), 0.0f);
    float lost_down = page ? V2_VERTICAL_SHIFT_CELLS * cells.y / cells.x * beyond.y : 0.0f;
    if (page && V2_SEEN_SLOPE * beyond.x + lost_down >= V2_SHIFT_LIMIT) return place.x;

    float row = clamp(place.y * cells.y - 0.5f, 0.0f, cells.y - 1.0f);
    float upper = min(floor(row), cells.y - 2.0f);
    float below = row - upper;
    float2 texel = 1.0f / float2(picture.field.x, 2u * picture.field.y);
    float first = (float)picture.content.x + 1.0f;
    float gather_v = ((float)picture.content.y + upper + 1.0f + (eye_sign > 0.0f ? (float)picture.field.y : 0.0f)) * texel.y;

    float origin = place.x;
    float low = place.x - 1.07f * V2_SHIFT_LIMIT, high = place.x + 1.07f * V2_SHIFT_LIMIT;
    [loop] for (int read = 0; read < 14; ++read) {
        float at = origin * cells.x - 0.5f;
        float cell = floor(at);
        float4 corners = EyeShifts.GatherRed(LinearSampler, float2((first + cell) * texel.x, gather_v));
        float2 ends = BetweenRows(corners.wz, corners.xy, below, cells.x);
        if (page) {
            float2 centre = cell + float2(0.5f, 1.5f);
            float2 lost = V2_SEEN_SLOPE * max(max(-centre, centre - cells.x), 0.0f) / cells.x + lost_down;
            ends = sign(ends) * max(abs(ends) - lost, 0.0f);
        }
        float slope = ends.y - ends.x;
        float start = (cell + 0.5f) / cells.x;
        float seen = 1.0f - eye_sign * slope * cells.x;  // zero in a covered cell: no output place comes from it
        float share = (place.x - start + eye_sign * ends.x) * cells.x / max(seen, 1e-6f);
        float exact = start + share / cells.x;
        if (seen > 1e-3f && share >= -1e-3f && share <= 1.001f) {
            origin = exact;
            break;
        }
        if (origin - place.x - eye_sign * (ends.x + slope * (at - cell)) < 0.0f) low = origin;
        else high = origin;
        origin = read < 4 && exact > low && exact < high ? exact : 0.5f * (low + high);
    }
    return origin;
}

// The place of the source this eye shows at `shown`; both run 0..1 over the whole source. The
// result may lie beside the picture; the draw repeats the picture's edge there.
float2 SourcePlace(float2 shown, float eye_sign) {
    AnalysedPicture picture;
    if (!WarpAuthorized() || !FindPicture(picture)) return shown;
    float2 extent = picture.area.zw - picture.area.xy;
    float2 place = (shown - picture.area.xy) / extent;
    float2 origin = float2(OriginAcross(place, eye_sign, picture), place.y);
    float2 inside = saturate(origin);
    if (video_roi_active == 0.0f || all(inside == origin)) {
        float2 cells = (float2)(picture.content.zw - picture.content.xy);
        origin.y = saturate(place.y + ShownRows.SampleLevel(LinearSampler, inside * cells / (4.0f * (float2)picture.row_grid), 0.0f));
    }
    return shown + (origin - place) * extent;
}

// The live renderer's entry point (sbs_reprojection_v2_live_ps.hlsl). It is defined here because the
// P010 entry calls it too, so both draws produce the same packed picture.
float4 main_ps(PS_INPUT input) : SV_TARGET {
    float2 shown;
    float eye_sign;
    if (!PackedToSource(input.TexCoord, shown, eye_sign)) return 0.0f;
    float taken;
    float4 scene = SceneColour(saturate(SourcePlace(shown, eye_sign)), taken);
    float3 letter;
    float cover = LetterCover(shown, eye_sign, letter);
    return float4(lerp(scene.rgb, letter, cover), scene.a);
}

#endif
