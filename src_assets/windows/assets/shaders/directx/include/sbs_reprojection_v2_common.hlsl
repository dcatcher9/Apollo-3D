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
    float4 video_picture_uv; // visible image in the player, independent of the analysed ROI
};

bool HasVideoPicture() {
    return all(video_picture_uv.zw > video_picture_uv.xy) &&
           all(video_picture_uv.xy >= 0.0f) && all(video_picture_uv.zw <= 1.0f);
}

bool InVideo(float2 p) {
    return all(p >= video_picture_uv.xy) && all(p < video_picture_uv.zw);
}

#include "include/host_sbs_letters.hlsl"

struct PS_INPUT {
    float4 Pos : SV_POSITION;
    float2 TexCoord : TEXCOORD0;
};

// The full-screen triangle covers a zero-origin packed viewport. Its
// interpolated UV divided by the pixel centre is the reciprocal extent.
// This also works where only one lane of a quad is outside the video.
float2 ProjectionPixel(PS_INPUT input) {
    float2 scale = max(float2(content_scale_x, content_scale_y), 1e-6f);
    return max(input.TexCoord / input.Pos.xy * float2(2.0f, 1.0f) / scale, 1e-7f);
}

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
    [branch] if (video_roi_active != 0.0f) {
        picture.area = video_roi_source_uv;
        picture.content = video_roi_tensor_content_rect;
        valid = VideoRoiRectValid() && VideoRoiContentValid(picture.field);
    }
    uint2 cells = picture.content.zw - picture.content.xy;
    return valid && all(cells >= 2u) && all(picture.row_grid == (cells + 3u) / 4u);
}

// The same convex combination of the two projected rows at every
// column preserves both source order and the sign of stereo disparity.
float2 SegmentShifts(float cell, float width, float first, float texel, float gather_v, float below, float lost_down) {
    float gather_u = (first + cell) * texel;
    float4 corners = EyeShifts.GatherRed(LinearSampler, float2(gather_u, gather_v));
    float2 ends = lerp(corners.wz, corners.xy, below);
    [branch] if (video_roi_active != 0.0f) {
        float2 centre = cell + float2(0.5f, 1.5f);
        float2 lost = V2_SEEN_SLOPE * max(max(-centre, centre - width), 0.0f) / width + lost_down;
        ends = sign(ends) * max(abs(ends) - lost, 0.0f);
    }
    return ends;
}

static const float INVERSE_REACH = 1.07f * V2_SHIFT_LIMIT;

// Walks to the cell that the output place comes from. Within one cell the shift is a straight line,
// so the origin follows exactly; a guess outside its cell narrows the bracket, and from the fifth
// read on the bracket is halved. The last read has to find it down to about a cell: twice the shift
// limit takes one read more. `place` is 0..1 over the analysed picture.
//
// The page beside a video follows the video's edge and returns to its own place no faster than the
// picture's own shifts may change; a whole picture simply continues its edge.
float OriginAcross(float2 place, float eye_sign, AnalysedPicture picture, float radius, out float2 coverage) {
    coverage = 0.0f;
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
    // Distance in output coordinates, location in source cells. A cut
    // visited during the inverse walk may lie beyond several short spans.
    float nearest = radius;
    float cutColumn = 0.0f;
    float low = place.x - INVERSE_REACH, high = place.x + INVERSE_REACH;
    [loop] for (int read = 0; read < 14; ++read) {
        float at = origin * cells.x - 0.5f;
        float cell = floor(at);
        float2 ends = SegmentShifts(cell, cells.x, first, texel.x, gather_v, below, lost_down);
        float slope = ends.y - ends.x;
        float start = (cell + 0.5f) / cells.x;
        float seen = 1.0f - eye_sign * slope * cells.x;  // zero in a covered cell: no output place comes from it
        float share = (place.x - start + eye_sign * ends.x) * cells.x / max(seen, 1e-6f);
        float exact = start + share / cells.x;
        if (seen > 1e-3f && share >= -1e-3f && share <= 1.001f) {
            // Only the part of each segment inside this pixel can cover it.
            // A short visible segment can fit between the centre and the cut.
            // Visit the nearer projected endpoint first. Bound work as for
            // the inverse lookup even on a long, almost collapsed surface.
            float2 fromCentre = max(0.0f, float2(share, 1.0f - share) * seen);
            float2 neighbour = cell + float2(-1.0f, 1.0f);
            float reach = radius * cells.x;
            [loop] for (int n = 0; n < 14 && min(fromCentre.x, fromCentre.y) < reach; ++n) {
                bool left = fromCentre.x < fromCentre.y;
                float next = left ? neighbour.x : neighbour.y;
                float2 adj = SegmentShifts(next, cells.x, first, texel.x, gather_v, below, lost_down);
                float span = 1.0f - eye_sign * (adj.y - adj.x) * cells.x;
                // Keep each side independently. When the centre is on a
                // narrow strip, both outer surfaces can cover this pixel.
                if (abs(span) <= 1e-3f) {
                    float width = (reach - min(fromCentre.x, fromCentre.y)) / cells.x;
                    coverage += left ? float2(width, 0.0f) : float2(0.0f, width);
                }
                // Stop this side at a cut or a reversal of projected order.
                float advance = span > 1e-3f ? span : reach;
                fromCentre += left ? float2(advance, 0.0f) : float2(0.0f, advance);
                neighbour += left ? float2(-1.0f, 0.0f) : float2(0.0f, 1.0f);
            }
            origin = exact;
            break;
        }
        float error = origin - place.x - eye_sign * (ends.x + slope * (at - cell));
        if (abs(seen) <= 1e-3f && abs(error) < nearest) {
            nearest = abs(error);
            cutColumn = cell + 1.0f;
        }
        if (error < 0.0f) low = origin;
        else high = origin;
        origin = read < 4 && exact > low && exact < high ? exact : 0.5f * (low + high);
    }
    // Use source order to select the opposite side. The signed distance
    // in output space is ambiguous when the cut goes through the centre.
    float covered = max(0.0f, radius - nearest);
    coverage = max(coverage, origin * cells.x < cutColumn ? float2(0.0f, covered) : float2(covered, 0.0f));
    return origin;
}

#include "include/sbs_video_picture.hlsl"

// The place of the source this eye shows at `shown`; both run 0..1 over the whole source. The
// result may lie beside the picture; the draw repeats the picture's edge there.
float2 SourcePlaceKnown(float2 shown, float eye_sign, float radius, out float2 coverage, AnalysedPicture picture) {
    float2 extent = picture.area.zw - picture.area.xy;
    float2 place = (shown - picture.area.xy) / extent;
    // A cropped analysis field ends at the player. Carry the displacement of
    // its last row beyond that row, never the colour of the last row.
    if (HasVideoPicture() && video_roi_active != 0.0f) place.y = saturate(place.y);
    float2 origin = float2(OriginAcross(place, eye_sign, picture, radius / extent.x, coverage), place.y);
    coverage *= extent.x;
    bool interior = HasVideoPicture() && InVideo(shown);
    float2 source = shown + (origin - place) * extent;
    float2 inside = saturate(origin);
    // The row field belongs to the column actually shown. An untapered step
    // can leave the player in just one eye and would lose that eye's lift.
    if (interior) {
        source.x = VideoOrigin(shown, source).x;
        inside.x = (source.x - picture.area.x) / extent.x;
    }
    if (HasVideoPicture() || video_roi_active == 0.0f || all(inside == origin)) {
        float2 cells = (float2)(picture.content.zw - picture.content.xy);
        float lift = ShownRows.SampleLevel(LinearSampler, inside * cells / (4.0f * (float2)picture.row_grid), 0.0f);
        // Exterior taps need the signed distance beyond the edge. Clamp
        // colour only after evaluating coverage, even at a cropped corner.
        if (interior) {
            source.y = VideoOrigin(shown, shown + float2(0.0f, lift * extent.y)).y;
        } else {
            float row = HasVideoPicture() ? place.y + lift : saturate(place.y + lift);
            source.y = shown.y + (row - place.y) * extent.y;
        }
    }
    return source;
}

float2 SourcePlace(float2 shown, float eye_sign, float radius, out float2 coverage) {
    coverage = 0.0f;
    AnalysedPicture picture;
    if (!WarpAuthorized() || !FindPicture(picture)) return shown;
    return SourcePlaceKnown(shown, eye_sign, radius, coverage, picture);
}

float2 SourcePlace(float2 shown, float eye_sign) {
    float2 unused;
    return SourcePlace(shown, eye_sign, 0.0f, unused);
}

#include "include/sbs_soft_edge.hlsl"

float ScenePixelWidth(float2 packed) {
    return 2.0f * abs(ddx(packed.x)) / max(content_scale_x, 1e-6f);
}

float3 SideTap(float2 shown, float eye_sign, float pixel, int side, float width, float adjustY = 0.0f) {
    float offset = (side == 0 ? -0.5f : 0.5f) * (pixel - width);
    float2 across = SourcePlace(shown + float2(offset, 0.0f), eye_sign);
    across.y += adjustY;
    if (HasVideoPicture()) across = VideoTexel(across);
    return float3(saturate(across), width / pixel);
}

float4 RowColour(float2 shown, float eye_sign, float pixel, float2 base, float2 coverage, float adjustY,
                 out float3 centre) {
    base.y += adjustY;
    if (HasVideoPicture()) base = VideoTexel(base);
    float taken;
    float4 scene = SceneColour(saturate(base), taken);
    centre = scene.rgb;
    // Average the visible portions of the pixel. Each side contributes
    // at its midpoint. Blending coordinates would sample hidden material.
    [branch] if (any(coverage > 0.0f)) {
        [loop] for (int side = 0; side < 2; ++side) {
            float width = coverage[side];
            [branch] if (width > 0.0f) {
                float3 tap = SideTap(shown, eye_sign, pixel, side, width, adjustY);
                scene.rgb += (SceneColour(tap.xy, taken).rgb - centre) * tap.z;
            }
        }
    }
    return scene;
}

// Measure curvature on four equal intervals. Move only the measurement
// window inwards at a boundary. Clamping individual samples there can
// hide the flat side of a step. The visible origins remain centred at y.
float RowBreak(float2 u, float y, float2 bounds, float texel, float cells, float3 profile) {
    float stepY = min(1.0f, 0.25f * (bounds.y - bounds.x));
    float centre = clamp(y, bounds.x + 2.0f * stepY, bounds.y - 2.0f * stepY);
    // Reuse the three samples already needed by the visibility fit.
    [branch] if (centre != y || stepY != 1.0f) {
        profile.x = EyeShifts.SampleLevel(LinearSampler, u + float2(0.0f, (centre - 2.0f * stepY) * texel), 0.0f);
        profile.y = EyeShifts.SampleLevel(LinearSampler, u + float2(0.0f, centre * texel), 0.0f);
        profile.z = EyeShifts.SampleLevel(LinearSampler, u + float2(0.0f, (centre + 2.0f * stepY) * texel), 0.0f);
    }
    float l = EyeShifts.SampleLevel(LinearSampler, u + float2(0.0f, (centre - stepY) * texel), 0.0f);
    float h = EyeShifts.SampleLevel(LinearSampler, u + float2(0.0f, (centre + stepY) * texel), 0.0f);
    float4 delta = float4(l - profile.x, profile.y - l, h - profile.y, profile.z - h) * cells;
    // The two linear interpolations spread one step over at most three
    // unit intervals. Its residual energy is at least span^2 (1/3 - 1/4).
    float4 residual = delta - 0.25f * (profile.z - profile.x) * cells;
    return sqrt(12.0f * dot(residual, residual));
}

// Resolve the visible colours of a sheared pixel. On a steep depth step
// evaluate each row at its own displacement and blend radiance. Mixing
// these displacements would reveal a horizontal strip of hidden texture.
float4 FootprintRows(float2 shown, float eye_sign, float2 base, AnalysedPicture grid, float filterWeight) {
    float2 cells = float2(grid.content.zw - grid.content.xy);
    float2 pitch = (grid.area.zw - grid.area.xy) / cells;
    float2 pos = (float2(base.x, shown.y) - grid.area.xy) / pitch - 0.5f;

    // Use the same displacement support as the inverse walk. Clamping a
    // texture coordinate must not extend an edge step across the desktop.
    float loss = 0.0f;
    [branch] if (video_roi_active != 0.0f) {
        float2 beyond = max(abs(pos + 0.5f - 0.5f * cells) - 0.5f * cells, 0.0f);
        loss = dot(beyond, float2(V2_SEEN_SLOPE, V2_VERTICAL_SHIFT_CELLS)) / cells.x;
        if (filterWeight == 0.0f && loss >= V2_SHIFT_LIMIT) return 0.0f;
    }
    // Look two pitches each way (support of both linear interpolants).
    float2 texel = rcp(float2(grid.field.x, 2u * grid.field.y));
    float2 start = grid.content.xy + 0.5f;
    if (eye_sign > 0.0f) start.y += grid.field.y;
    float2 u = float2(start.x + clamp(pos.x, 0.0f, cells.x - 1.0f), start.y) * texel;
    float2 bounds = float2(0.0f, cells.y - 1.0f);
    [branch] if (HasVideoPicture()) {
        float2 limits = float2(VideoTexel(0.0f).y, VideoTexel(1.0f).y);
        bounds = clamp((limits - grid.area.y) / pitch.y - 0.5f, bounds.x, bounds.y);
    }
    float3 v = clamp(pos.y + float3(-2.0f, 0.0f, 2.0f), bounds.x, bounds.y);
    float a = EyeShifts.SampleLevel(LinearSampler, u + float2(0.0f, v.x * texel.y), 0.0f);
    float c = EyeShifts.SampleLevel(LinearSampler, u + float2(0.0f, v.z * texel.y), 0.0f);
    float span = (c - a) * cells.x;
    float reach = abs(span);
    [branch] if (video_roi_active != 0.0f) {
        float2 effective = sign(float2(a,c)) * max(abs(float2(a,c)) - loss, 0.0f);
        reach = abs(effective.y - effective.x) * cells.x;
    }
    // The residual can only lower this upper bound, never activate a flat pixel.
    [branch] if (filterWeight == 0.0f && reach <= V2_ROW_STEP_CELLS) return 0.0f;
    float b = EyeShifts.SampleLevel(LinearSampler, u + float2(0.0f, v.y * texel.y), 0.0f);
    float separation = 0.0f;
    [branch] if (reach > V2_ROW_STEP_CELLS) {
        float jump = RowBreak(u, pos.y, bounds, texel.y, cells.x, float3(a, b, c));
        separation = smoothstep(V2_ROW_STEP_CELLS, 2.0f * V2_ROW_STEP_CELLS, min(reach, jump));
        if (filterWeight == 0.0f && separation == 0.0f) return 0.0f;
    }
    float residual = (b - clamp(b, min(a, c), max(a, c))) * cells.x;
    float prior = saturate(0.5f + (b - 0.5f * (a + c)) * cells.x * span / max(span * span, V2_ROW_STEP_CELLS * V2_ROW_STEP_CELLS));
    // Two translated sheets predict the centre shift and their own shift
    // at each proposed origin. Each squared residual is in field cells.
    float2 cols = clamp(pos.x + eye_sign * (float2(a,c) - b) * cells.x, 0.0f, cells.x - 1.0f);
    float4 measured;
    measured.x = EyeShifts.SampleLevel(LinearSampler, (start + float2(cols.x,v.y)) * texel, 0.0f);
    measured.y = EyeShifts.SampleLevel(LinearSampler, (start + float2(cols.y,v.y)) * texel, 0.0f);
    measured.z = EyeShifts.SampleLevel(LinearSampler, (start + float2(cols.x,v.x)) * texel, 0.0f);
    measured.w = EyeShifts.SampleLevel(LinearSampler, (start + float2(cols.y,v.z)) * texel, 0.0f);
    float4 error = (measured - float4(b, b, a, c)) * cells.x;

    float coherence = rcp(1.0f + dot(error,error));
    float q = separation / (1.0f + residual*residual + dot(error,error));
    return float4(pitch.x * rsqrt(coherence), q, 2.0f*pitch.y, lerp(0.5f, prior, coherence));
}

struct RowSample {
    float2 tap;
    float2 at;
    float2 coverage;
    float adjustY;
};

// Fit the first moment in the inverse map, where a highly compressed surface
// has already disappeared. The two visible origins, not the field gradients,
// are the endpoints of the line segment. Degeneracy tends to equal weights.
float RowPair(float2 shown, float eye, float2 pixel, float4 rows, float2 base,
              AnalysedPicture grid, out RowSample pair[2]) {
    float dy = lerp(0.25f * pixel.y, rows.z, rows.y);
    [loop] for (int k=0; k<2; ++k) {
        float y = shown.y + (k == 0 ? -dy : dy);
        // Keep a colour lookup on the same side of the picture boundary
        // as its centre. Only the exterior projection may leave the video.
        pair[k].tap = float2(shown.x, HasVideoPicture() ? VideoTexel(float2(shown.x, y)).y : saturate(y));
        pair[k].at = SourcePlaceKnown(pair[k].tap, eye, 0.5f * pixel.x, pair[k].coverage, grid);
    }
    float span = (pair[1].at.x - pair[0].at.x) / rows.x;
    float centre = (base.x - 0.5f * (pair[0].at.x + pair[1].at.x)) / rows.x;
    // Keep the field prior in unresolved regions. In covered regions the
    // inverse residual dominates in proportion to its squared screen span.
    float w = saturate((rows.w + (centre + 0.5f * span) * span) / (1.0f + span * span));
    // Undo only the distance actually traversed, retaining the local lift.
    pair[0].adjustY = (shown.y - pair[0].tap.y) - 0.5f * w * pixel.y;
    pair[1].adjustY = (shown.y - pair[1].tap.y) + 0.5f * (1.0f - w) * pixel.y;
    return w;
}

float3 FootprintColour(float2 shown, float eye_sign, float2 pixel, float4 rows, float2 base, AnalysedPicture grid) {
    RowSample pair[2];
    float w = RowPair(shown, eye_sign, pixel, rows, base, grid, pair);
    float3 sum = 0.0f;
    [loop] for (int i = 0; i < 2; ++i) {
        float3 unused;
        sum += RowColour(pair[i].tap, eye_sign, pixel.x, pair[i].at, pair[i].coverage, pair[i].adjustY, unused).rgb * (i==0 ? 1.0f-w : w);
    }
    return sum;
}

// Cardinal cubic reconstruction replaces only the centre's own contribution.
// Side and half-row samples retain their original colours and weights.
float4 CubicKernel(float f) {
    float g = 1.0f - f;
    return float4(-0.5f * f * g * g, 1.0f - f * f * (2.5f - 1.5f * f),
                  1.0f - g * g * (2.5f - 1.5f * g), -0.5f * g * f * f);
}

bool InteriorSupport(float2 cell, float2 dimensions) {
    float2 lo = 0.0f, hi = dimensions;
    [branch] if (video_roi_active != 0.0f) {
        lo = video_roi_source_uv.xy * dimensions;
        hi = video_roi_source_uv.zw * dimensions;
    }
    [branch] if (HasVideoPicture()) {
        lo = max(lo, video_picture_uv.xy * dimensions);
        hi = min(hi, video_picture_uv.zw * dimensions);
    }
    if (any(cell - 0.5f < lo) || any(cell + 2.5f >= hi)) return false;
    // Each midpoint covers one of the four 2x2 blocks. Their alphas
    // are nonnegative, so a single removed text pixel vetoes the kernel.
    [branch] if (subtitle_render_control.x == 1u) {
        float2 start = cell - float2(subtitle_render_source.xy);
        float2 span = float2(subtitle_render_source.zw);
        if (any(start < 1.0f) || any(start + 2.0f >= span)) return false;
        float ink = LetterBehind.SampleLevel(LinearSampler, start / span, 0.0f).a;
        ink += LetterBehind.SampleLevel(LinearSampler, (start + float2(2.0f, 0.0f)) / span, 0.0f).a;
        ink += LetterBehind.SampleLevel(LinearSampler, (start + float2(0.0f, 2.0f)) / span, 0.0f).a;
        ink += LetterBehind.SampleLevel(LinearSampler, (start + 2.0f) / span, 0.0f).a;
        if (ink > 0.0f) return false;
    }
    return true;
}

float3 Reconstruct(float2 cell, float2 phase) {
    float4 cx = CubicKernel(phase.x), cy = CubicKernel(phase.y);
    float3 value = 0.0f;
    float3 low = 65504.0f, high = -65504.0f;
    [unroll] for (int y = 0; y < 4; ++y) {
        float3 row = 0.0f;
        [unroll] for (int x = 0; x < 4; ++x) {
            float3 texel = SourceColor.Load(int3(int2(cell) + int2(x - 1, y - 1), 0)).rgb;
            row += texel * cx[x];
            if (x > 0 && x < 3 && y > 0 && y < 3) {
                low = min(low, texel);
                high = max(high, texel);
            }
        }
        value += row * cy[y];
    }
    return clamp(value, low, high);
}

// Share the exact footprint and quad derivatives with the offline sampling trace.
bool SceneFootprint(PS_INPUT input, out float2 shown, out float eye_sign, out float2 size,
                    out float2 base, out float2 coverage, out float filterWeight, out float detail, out float4 rows) {
    float pixel = ScenePixelWidth(input.TexCoord);
    float height = abs(ddy(input.TexCoord.y)) / max(content_scale_y, 1e-6f);
    size = max(float2(pixel, height), 1e-7f);
    bool valid = PackedToSource(input.TexCoord, shown, eye_sign);
    coverage = 0.0f;
    base = shown;
    AnalysedPicture support;
    bool active = valid && WarpAuthorized() && FindPicture(support);
    if (active) base = SourcePlaceKnown(shown, eye_sign, 0.5f * pixel, coverage, support);

    // Differentiate displacement before any returns. Never join the two
    // eyes or a padded lane. Include cuts falling between derivative quads.
    float2 displacement = (base - shown) / size;
    float lane = valid ? eye_sign : 0.0f;
    float2 dx = ddx_fine(displacement);
    float2 dy = ddy_fine(displacement);
    float across = ddx_fine(lane) == 0.0f ? dot(dx, dx) : 0.0f;
    float down = ddy_fine(lane) == 0.0f ? dot(dy, dy) : 0.0f;
    float covered = (coverage.x + coverage.y) / size.x;
    float cut = smoothstep(0.0f, 0.125f, covered);
    filterWeight = max(cut, smoothstep(0.5f, 2.0f, across + down));
    // Derivatives on a single quad can miss the other side of the step.
    rows = 0.0f;
    if (active && (!HasVideoPicture() || InVideo(shown))) {
        rows = FootprintRows(shown, eye_sign, base, support, filterWeight);
        filterWeight = max(filterWeight, rows.y);
    }
    // Compare the source area sampled per output pixel with one texel.
    // Keep derivatives within this eye and inside the picture.
    float2 dimensions = LetterSourceSize();
    float2 stepX = ddx_fine(base) * dimensions;
    float2 stepY = ddy_fine(base) * dimensions;
    float footprint = 0.5f * (dot(stepX, stepX) + dot(stepY, stepY));
    // A cut or shear starting to enter a pixel must not switch its entire
    // centre back to bilinear. Spend only the remaining centre weight.
    float centreWeight = (1.0f - filterWeight) * saturate(1.0f - covered);
    detail = centreWeight * smoothstep(0.0f, 0.2f, 1.0f - footprint);
    if (ddx_fine(lane) != 0.0f || ddy_fine(lane) != 0.0f) detail = 0.0f;
    return valid;
}

// Both live RGB and fused P010 use the same scene reconstruction.
float4 main_ps(PS_INPUT input) : SV_TARGET {
    float2 shown, size, base, coverage;
    float eye_sign, filterWeight, detail;
    float4 rows;
    if (!SceneFootprint(input, shown, eye_sign, size, base, coverage, filterWeight, detail, rows)) return 0.0f;
    float pixel = size.x;
    float2 dimensions = LetterSourceSize();
    [branch] if (HasVideoPicture() && !InVideo(shown)) {
        float4 plate = SourceColor.SampleLevel(LinearSampler, shown, 0.0f);
        float3 projected;
        float alpha = VideoCoverage(shown, eye_sign, ProjectionPixel(input), projected);
        plate.rgb = plate.rgb * (1.0f - alpha) + projected;
        return plate;
    }
    float3 centre;
    float4 scene = RowColour(shown, eye_sign, pixel, base, filterWeight < 1.0f ? coverage : 0.0f, 0.0f, centre);
    // Keep the two expensive paths independent. Either or both may contribute.
    [branch] if (filterWeight > 0.0f) {
        AnalysedPicture grid;
        if (WarpAuthorized() && FindPicture(grid)) {
            scene.rgb = lerp(scene.rgb, FootprintColour(shown, eye_sign, size, rows, base, grid), filterWeight);
        }
    }
    [branch] if (detail > 0.0f) {
        float2 texel = base * dimensions - 0.5f;
        float2 cell = floor(texel);
        AnalysedPicture picture;
        [branch] if (WarpAuthorized() && FindPicture(picture) && InteriorSupport(cell, dimensions)) {
            scene.rgb += (Reconstruct(cell, texel - cell) - centre) * detail;
        }
    }
    scene.rgb = RestoreSoftEdge(shown, eye_sign, base, scene.rgb);
    float3 letter;
    float cover = LetterCover(shown, eye_sign, letter);
    return float4(lerp(scene.rgb, letter, cover), scene.a);
}

#endif
