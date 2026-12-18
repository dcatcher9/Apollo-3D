// SPDX-License-Identifier: GPL-3.0-only
// The text mask of an observation whose text is given to the host instead of found by it.
//
// A Game 3D text game's helper publishes the coverage of every piece of text the game draws, in
// the game's own colours. That picture is the mask. This file turns it into the same matte the
// mask network's pass (host_sbs_text_mask_cs.hlsl) makes for a video subtitle: one word per
// pixel of the rows the text is in, 1 where the pixel is protected (as text). Everything after the matte,
// the plane, the identity and the pin, is the shared chain's and knows nothing of where the
// matte came from.
//
// The helper knows when a game draws text, not when the game shows it: an engine draws a whole
// line at once and reveals it glyph by glyph, fades each glyph in as it types it, and hides its
// dialogue without drawing anything. So the text is trusted only where the picture shows it.
//
// A letter is on screen when the picture differs inside the letter from just outside it, the way
// the letter's colour says it should. For a texel inside a glyph the nearest texel clear of every
// glyph stands for the picture without the text. With coverage c and colour t the text would move
// the picture from that reference r by c * (t - r); the picture has moved by its own colour less
// r. How much of the first the second holds is how far the letter is there: 0 not at all, 1 as
// the helper drew it. It asks for no second colour, so plain text is judged like outlined text;
// it holds at any opacity, so a letter is judged while it fades; and a scene that only has the
// letter's colour, inside and outside alike, measures 0.
//
// No texel answers alone. Over the texels of a stretch the two are summed: what the text would
// do to the picture, as the square of that move, and how much of it the picture holds, as the
// product of the two moves. Their ratio is how far the stretch is there. A faint letter adds
// little to either sum and a solid one much, so letters still fading in are judged from their
// first frames once enough of them stand together, and what the scene adds by chance cancels
// over the texels instead of passing one by one. Text the colour of what is behind it adds
// nothing: it cannot be judged, and cannot be seen either.
//
// Three passes, in this order:
//   given_observe_main  every pixel of the rows: the sums of its stretch
//   given_judge_main    one group per block of columns: which stretches the picture shows
//   given_matte_main    every pixel of the rows: the matte, its opacity and the picture's copy
#include "include/depth_color.hlsl"
#include "include/host_sbs_text_protection_layout.hlsl"

Texture2D<float4> InputTexture : register(t0);  // the captured picture
Texture2D<float4> GivenCoverage : register(t1); // the helper's text, premultiplied, alpha is coverage
SamplerState LinearSampler : register(s0);

// The whole text: [0] texels judged, [1] and [2] their two sums.
RWStructuredBuffer<uint> GivenVerdict : register(u0);
RWStructuredBuffer<uint> GivenCells : register(u1);
RWTexture2D<uint> TextMatte : register(u2);   // 1 where the pixel is protected (text)
RWTexture2D<uint> TextAlpha8 : register(u3);  // its opacity, 0 to 255, where the picture shows it
RWTexture2D<float4> TextBand : register(u4);  // the picture under the rows, as display colour

cbuffer GivenMaskConstants : register(b0) {
    uint4 given_source;  // the analysed picture: width, height, and its left, top in the captured texture
    uint4 given_rows;    // rows of the analysed picture: the matte's first row and row count, the current text's first and end row (equal when nothing is given)
    float4 given_rect;   // the game's picture in analysed-picture pixels: left, top, 1/width, 1/height
    uint4 given_colour;  // colour mode of the capture, SDR white of an HDR capture (float bits, scRGB), 0, 0
};

// A game types a line in, hides one line and leaves another, and shows a name while the words
// under it are still coming. So text answers for itself stretch by stretch: a cell is one row
// of one block of 64 columns. Its first word holds, a byte each, the texels of the text, the
// interior texels judged and the other solid texels judged, and in its top bit the cell's
// answer. The second word holds the interior texels' two sums, 16 bits each, and the third the
// other solid texels'. One word after the last cell says whether the text as a whole is shown.
static const uint GivenCellWords = TEXT_GIVEN_CELL_WORDS;
static const uint GivenBlockColumns = TEXT_GIVEN_BLOCK_COLUMNS;
static const uint GivenBlockLimit = TEXT_GIVEN_BLOCK_LIMIT;
static const uint GivenRowLimit = TEXT_GIVEN_ROW_LIMIT;
static const uint GivenWholeShown = GivenRowLimit * GivenBlockLimit * GivenCellWords;
// How far a texel looks for the picture without the text, in texels of the coverage picture.
static const uint GivenReach = 12u;
// A texel of the text has the opacity the shared chain protects from.
static const float GivenCutoff = (float)TEXT_MASK_CUTOFF_ALPHA8 / 255.0f;

uint GivenCell(uint row, uint block) {
    return (row * GivenBlockLimit + block) * GivenCellWords;
}

bool GivenConstantsValid() {
    uint texture_w, texture_h;
    InputTexture.GetDimensions(texture_w, texture_h);
    return given_source.x != 0u && given_source.y != 0u && given_rows.y != 0u &&
        given_rows.x <= given_source.y && given_rows.y <= given_source.y - given_rows.x &&
        given_rows.z >= given_rows.x && given_rows.z <= given_rows.w &&
        given_rows.w <= given_rows.x + given_rows.y &&
        given_source.z <= texture_w && given_source.x <= texture_w - given_source.z &&
        given_source.w <= texture_h && given_source.y <= texture_h - given_source.w &&
        all(isfinite(given_rect)) && all(given_rect.zw > 0.0f) &&
        given_colour.x <= 2u && given_colour.z == 0u && given_colour.w == 0u;
}

// The helper's picture at a pixel of the analysed picture, premultiplied; nothing outside the
// rows it is current for or outside the game's picture. Its other rows still hold earlier lines.
bool GivenInText(int2 pixel) {
    if (pixel.x < 0 || pixel.y < (int)given_rows.z || pixel.y >= (int)given_rows.w || pixel.x >= (int)given_source.x) return false;
    float2 uv = (float2(pixel) + 0.5f - given_rect.xy) * given_rect.zw;
    return all(uv >= 0.0f) && all(uv < 1.0f);
}

float4 GivenDrawn(int2 pixel) {
    float2 uv = (float2(pixel) + 0.5f - given_rect.xy) * given_rect.zw;
    return GivenCoverage.SampleLevel(LinearSampler, uv, 0);
}

float3 GivenCaptured(int2 pixel) {
    return InputTexture.Load(int3(pixel + int2(given_source.zw), 0)).rgb;
}

// The captured picture as the display code values the game drew. An HDR capture holds SDR
// content scaled by the desktop's SDR white, which is undone exactly; the tone curve the depth
// input uses there would move a colour by more than the comparison allows.
float3 GivenShownColour(float3 c) {
    float white = asfloat(given_colour.y);
    if (given_colour.x == 2u && isfinite(white) && white > 0.0f) return DepthLinearToSrgb(max(c, 0.0f) / white);
    return DepthColorToSrgb(c, given_colour.x);
}

// One texel's part of the two sums, as whole numbers so that texels add them in any order. Both
// moves are within the display's range in each of three colours, so their product is within 3
// either way and the square within 3: the product is kept in 128ths above an offset of 384 for
// each texel, and the square in 256ths. Neither passes 768, and the 64 texels of a cell fit 16
// bits.
uint GivenThereWord(float product) {
    return (uint)round(clamp(product, -3.0f, 3.0f) * 128.0f + 384.0f);
}
uint GivenWouldWord(float square) {
    return (uint)round(min(square, 3.0f) * 256.0f);
}
// Enough to judge: 16 texels, and between them about what 16 texels of white text on black
// would do at a fifth of full strength. Less leaves the answer to more text.
bool GivenJudged(uint judged, uint would) {
    return judged >= 16u && would >= 512u;
}
// A quarter of what the text would do must be there: where a line is being typed the stretch
// ahead of the letters is protected with them, and no letter waits for the next. Hidden text
// over a scene measures about nothing, and a line the screen is still bringing in passes at a
// quarter of its strength.
bool GivenQuarterThere(uint judged, uint there, uint would) {
    float held = (float)((int)there - 384 * (int)judged) / 128.0f;
    return held >= 0.25f * (float)would / 256.0f;
}

static const int2 GivenAround[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};

[numthreads(16, 16, 1)]
void given_observe_main(uint3 id : SV_DispatchThreadID) {
    if (!GivenConstantsValid() || id.x >= given_source.x || id.y >= given_rows.y) return;
    int2 pixel = int2(id.x, id.y + given_rows.x);
    // Only the current text counts: glyphs of earlier lines left in other rows of the coverage
    // picture match a reference without text and would vouch for text that is not there.
    if (!GivenInText(pixel)) return;
    float4 text = GivenDrawn(pixel);
    float coverage = text.a;
    uint block = id.x / GivenBlockColumns;
    bool counted = id.y < GivenRowLimit && block < GivenBlockLimit;
    uint cell = GivenCell(id.y, block);
    if (coverage < GivenCutoff) return;
    if (counted) InterlockedAdd(GivenCells[cell], 1u);
    // One texel of the coverage picture in pixels, where the game's picture is enlarged.
    uint coverage_width, coverage_height;
    GivenCoverage.GetDimensions(coverage_width, coverage_height);
    int texel = (int)max(1.0f, round(1.0f / (given_rect.z * float(max(coverage_width, 1u)))));
    float3 colour = saturate(text.rgb / coverage);
    bool interior = true;
    [unroll] for (uint side = 0u; side < 4u; ++side) {
        int2 beside = pixel + GivenAround[side] * texel;
        float4 other = GivenInText(beside) ? GivenDrawn(beside) : float4(0.0f, 0.0f, 0.0f, 0.0f);
        interior = interior && other.a > 0.0f && abs(other.a - coverage) <= 0.1f &&
            all(abs(saturate(other.rgb / max(other.a, 1.0e-4f)) - colour) <= 0.1f);
    }
    if (!interior && coverage < 0.95f) return;
    // The nearest clear texel that has another clear texel beyond it, nearest first in the four
    // directions. That one is the reference.
    bool found = false;
    int2 outside = pixel;
    [loop] for (uint probe = 0u; probe < 4u * GivenReach; ++probe) {
        int2 step = GivenAround[probe & 3u] * texel;
        int2 at = pixel + step * (int)(probe / 4u + 1u);
        int2 beyond = at + step;
        if (!GivenInText(at) || !GivenInText(beyond)) continue;
        if (GivenDrawn(at).a > 0.02f || GivenDrawn(beyond).a > 0.02f) continue;
        outside = beyond;
        found = true;
        break;
    }
    if (!found) return;
    // Both sides as display code values, whatever the capture's transfer. The text is within
    // the display's range, so a highlight beyond it counts as white.
    float3 reference = GivenShownColour(GivenCaptured(outside));
    float3 picture = GivenShownColour(GivenCaptured(pixel));
    if (!all(isfinite(reference)) || !all(isfinite(picture))) return;
    reference = saturate(reference);
    float3 predicted = coverage * (colour - reference);
    float3 change = saturate(picture) - reference;
    float square = dot(predicted, predicted);
    // More than the text can do at a texel is the scene's doing, either way: no texel holds
    // more than one and a half times its own part.
    uint there = GivenThereWord(clamp(dot(change, predicted), -1.5f * square, 1.5f * square));
    uint would = GivenWouldWord(square);
    InterlockedAdd(GivenVerdict[TEXT_GIVEN_VERDICT_JUDGED], 1u);
    InterlockedAdd(GivenVerdict[TEXT_GIVEN_VERDICT_THERE], there);
    InterlockedAdd(GivenVerdict[TEXT_GIVEN_VERDICT_WOULD], would);
    if (counted) {
        InterlockedAdd(GivenCells[cell], interior ? 0x100u : 0x10000u);
        InterlockedAdd(GivenCells[cell + (interior ? 1u : 2u)], (there << 16u) | would);
    }
}

// A stretch is a run of rows that hold texels of the text in a block or in the block on either
// side of it, and it is judged over those three blocks. Its interior texels decide; where they
// are not enough to judge the other solid texels are summed with them; and a stretch with too
// little of either is left to the whole text, which must then be there by the same quarter.
groupshared uint GivenLineBits[GivenRowLimit / 32u];
groupshared uint GivenGlyphBits[GivenRowLimit / 32u];

bool GivenRowShown(uint row) {
    return (GivenLineBits[row >> 5u] & (1u << (row & 31u))) != 0u;
}
bool GivenRowHasGlyphs(uint row) {
    return (GivenGlyphBits[row >> 5u] & (1u << (row & 31u))) != 0u;
}

// One group is one block of columns: it judges that block's stretches and leaves each cell's
// answer in the cell's top bit. One thread does all of it; the group size only names the block.
[numthreads(1, 1, 1)]
void given_judge_main(uint3 group : SV_GroupID) {
    if (!GivenConstantsValid()) return;
    uint block = group.x;
    uint rows = min(given_rows.y, GivenRowLimit);
    uint blocks = min((given_source.x + GivenBlockColumns - 1u) / GivenBlockColumns, GivenBlockLimit);
    if (block >= blocks) return;
    [loop] for (uint word = 0u; word < GivenRowLimit / 32u; ++word) {
        GivenLineBits[word] = 0u;
        GivenGlyphBits[word] = 0u;
    }
    bool whole = GivenJudged(GivenVerdict[TEXT_GIVEN_VERDICT_JUDGED], GivenVerdict[TEXT_GIVEN_VERDICT_WOULD]) &&
        GivenQuarterThere(GivenVerdict[TEXT_GIVEN_VERDICT_JUDGED], GivenVerdict[TEXT_GIVEN_VERDICT_THERE],
                          GivenVerdict[TEXT_GIVEN_VERDICT_WOULD]);
    // Rows and columns past the record are left to the whole text.
    if (block == 0u && whole) InterlockedOr(GivenCells[GivenWholeShown], 1u);
    uint first = block > 0u ? block - 1u : 0u;
    uint last = min(block + 1u, blocks - 1u);
    // Judged texels, how much is there and how much would be: the interior's, then with the
    // other solid texels.
    uint3 interior = uint3(0u, 0u, 0u), every = uint3(0u, 0u, 0u);
    bool in_run = false;
    [loop] for (uint row = 0u; row < rows; ++row) {
        uint glyphs = 0u;
        uint3 row_interior = uint3(0u, 0u, 0u), row_solid = uint3(0u, 0u, 0u);
        [loop] for (uint beside = first; beside <= last; ++beside) {
            uint base = GivenCell(row, beside);
            uint counts = GivenCells[base], inside = GivenCells[base + 1u], others = GivenCells[base + 2u];
            glyphs += counts & 0xffu;
            row_interior += uint3((counts >> 8u) & 0xffu, inside >> 16u, inside & 0xffffu);
            row_solid += uint3((counts >> 16u) & 0xffu, others >> 16u, others & 0xffffu);
        }
        if (glyphs != 0u) {
            GivenGlyphBits[row >> 5u] |= 1u << (row & 31u);
            interior += row_interior;
            every += row_interior + row_solid;
            in_run = true;
        }
        // The last row of a run carries its answer.
        if (in_run && (glyphs == 0u || row + 1u >= rows)) {
            uint answer_row = glyphs != 0u ? row : row - 1u;
            bool shown = GivenJudged(interior.x, interior.z) ? GivenQuarterThere(interior.x, interior.y, interior.z) :
                         GivenJudged(every.x, every.z) ? GivenQuarterThere(every.x, every.y, every.z) : whole;
            if (shown) GivenLineBits[answer_row >> 5u] |= 1u << (answer_row & 31u);
            interior = uint3(0u, 0u, 0u);
            every = uint3(0u, 0u, 0u);
            in_run = false;
        }
    }
    // Every other row of the stretch takes the answer of the row below it.
    [loop] for (uint back = rows; back > 0u; --back) {
        uint at = back - 1u;
        if (GivenRowHasGlyphs(at) && back < rows && GivenRowHasGlyphs(back) && GivenRowShown(back))
            GivenLineBits[at >> 5u] |= 1u << (at & 31u);
        if (GivenRowHasGlyphs(at) && GivenRowShown(at))
            InterlockedOr(GivenCells[GivenCell(at, block)], 0x80000000u);
    }
}

// The matte of the rows: a pixel is protected when its coverage reaches the cutoff and the
// picture shows its stretch. The opacity is kept for the same pixels and no others, so the
// matte is the opacity at or above the cutoff, as the mask network's is. The picture under the
// rows is copied as display colour for the draw's check that it still shows what was masked.
// A frame for which nothing is given runs this pass alone, with no text rows: its matte is
// empty and its copy of the picture is its own.
groupshared uint tileInk;
[numthreads(TEXT_MASK_TILE, TEXT_MASK_TILE, 1)]
void given_matte_main(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
    if (!lane) tileInk = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint matte_w, matte_h;
    TextMatte.GetDimensions(matte_w, matte_h);
    if (id.x < matte_w && id.y < matte_h) {
        uint alpha8 = 0u;
        bool valid = GivenConstantsValid() && matte_w == given_source.x && matte_h == given_rows.y;
        int2 pixel = int2(id.x, id.y + given_rows.x);
        if (valid && GivenInText(pixel)) {
            uint block = id.x / GivenBlockColumns;
            bool shown = id.y < GivenRowLimit && block < GivenBlockLimit ?
                (GivenCells[GivenCell(id.y, block)] & 0x80000000u) != 0u :
                GivenCells[GivenWholeShown] != 0u;
            if (shown) alpha8 = (uint)round(saturate(GivenDrawn(pixel).a) * 255.0f);
        }
        uint alphaWidth, alphaHeight;
        TextAlpha8.GetDimensions(alphaWidth, alphaHeight);
        if (alphaWidth) TextAlpha8[id.xy] = alpha8;
        bool ink = alpha8 >= TEXT_MASK_CUTOFF_ALPHA8;
        TextMatte[id.xy] = ink ? 1u : 0u;
        if (ink) InterlockedOr(tileInk, 1u);
        float4 band = float4(0.0f, 0.0f, 0.0f, 0.0f);
        if (valid) {
            float3 captured = GivenCaptured(pixel);
            float3 display = DepthColorToSrgb(captured, given_colour.x);
            if (all(isfinite(captured)) && all(isfinite(display))) band = float4(display, 1.0f);
        }
        TextBand[id.xy] = band;
    }
    GroupMemoryBarrierWithGroupSync();
    if (!lane && tileInk) InterlockedOr(GivenVerdict[TEXT_GIVEN_VERDICT_INK], 1u);
}
