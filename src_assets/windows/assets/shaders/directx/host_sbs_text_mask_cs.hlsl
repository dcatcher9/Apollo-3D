// The native half of the text mask model: one protection opacity per pixel of the band, the
// greater of the text's and the corner logos', from the network's coarse maps and the band's own
// colours.
//
// The network (the band stretched to its input, nineteen planes that size out) gives per cell
//   plane 0       the probability that the cell lies in a level line of text (not read here)
//   plane 1  lo   logit of "all of this cell is text ink"   (level text outside logos)
//   plane 2  hi   logit of "some of this cell is text ink"
//   planes 3..8   six features for the text's small network below
//   plane 9, 10   lo and hi of a logo's ink, where a logo is; the network keeps them to the
//                 picture's four corners and gives -20 elsewhere
//   planes 11..16 six features for the logo's small network, from the logo's own decoder
//   plane 17, 18  the overlay units' box and core logits (not read here)
// For a native pixel, L is the least lo and H the greatest hi of the four cells around it, and the
// opacity is L + (H - L) * s. s comes from a small network that reads the pixel, its differences
// to sixteen neighbours and the planes at the pixel. So the middle of a stroke and open
// background are settled by the network that sees whole strokes, and the small network decides
// only next to an edge. A pixel whose H is under `skip` can never reach the cutoff and is empty.
// Text and logo each give such an opacity, rounded to eight bits; the protection is the greater
// of the two, as the model's own prediction is. One opacity and one matte leave the pass.
//
// The weights of the two small networks (text, then logo) are data, not source: MaskWeights holds
// them as rows of float4 (models/text_mask_small_weights.bin).

#include "include/depth_coordinate_v2_contract.generated.hlsl"
#include "include/host_sbs_text_protection_layout.hlsl"

Texture2D<float4> DisplayBand : register(t0);      // the band as display colour, native size
StructuredBuffer<float> CoarseMaps : register(t1); // 19 x MAP_HEIGHT x MAP_WIDTH, plane after plane
StructuredBuffer<float4> MaskWeights : register(t2);
RWTexture2D<uint> TextAlpha8 : register(u0);       // the protection opacity, 0 to 255
RWTexture2D<uint> TextMatte : register(u1);        // 1 protected as text, 2 only as a corner logo, else 0

cbuffer TextMaskConstants : register(b0) {
    uint band_width;
    uint band_height;
    uint radius_third;   // max(3, round(band_width / 960) + 1), round half to even
    uint radius_fourth;  // max(4, round(1.5 * band_width / 960) + 1), round half to even
    uint hidden_first;   // width of the small network's first layer: a multiple of 4, at most 48
    uint hidden_second;  // width of its second layer: a multiple of 4, at most 24
    float skip;          // 0.1 as trained
    uint reserved;
};

// The network's planes have the size the contract gives its output.
#define MAP_WIDTH ((int)V2_TEXT_MASK_OUTPUT_WIDTH)
#define MAP_HEIGHT ((int)V2_TEXT_MASK_OUTPUT_HEIGHT)
#define MAP_CELLS (MAP_WIDTH * MAP_HEIGHT)
#define FEATURES 6
#define INPUT_ROWS 15  // 59 inputs in rows of four, the last padded with a zero
#define MAX_FIRST 48
#define MAX_SECOND 24

float Sigmoid(float v) {
    return 1.0f / (1.0f + exp(-v));
}

// Rows of one small network: first layer (hidden_first x 15), its biases (hidden_first / 4),
// second layer (hidden_second x hidden_first / 4), its biases, the last layer, its bias.
uint HeadRows() {
    uint quarter_first = hidden_first / 4u;
    uint quarter_second = hidden_second / 4u;
    return hidden_first * INPUT_ROWS + quarter_first + hidden_second * quarter_first +
           quarter_second + quarter_second + 1u;
}

float SmallNetwork(float4 inputs[INPUT_ROWS], uint base) {
    uint quarter_first = hidden_first / 4u;
    uint quarter_second = hidden_second / 4u;
    float4 first[MAX_FIRST / 4];
    uint bias_first = base + hidden_first * INPUT_ROWS;
    [loop]
    for (uint q = 0u; q < quarter_first; ++q) {
        float unit[4];
        [loop]
        for (uint c = 0u; c < 4u; ++c) {
            uint row = base + (q * 4u + c) * INPUT_ROWS;
            float s = 0.0f;
            [loop]
            for (uint k = 0u; k < INPUT_ROWS; ++k) s += dot(MaskWeights[row + k], inputs[k]);
            unit[c] = s;
        }
        first[q] = max(MaskWeights[bias_first + q] + float4(unit[0], unit[1], unit[2], unit[3]), 0.0f);
    }
    uint second_base = bias_first + quarter_first;
    uint bias_second = second_base + hidden_second * quarter_first;
    float4 second[MAX_SECOND / 4];
    [loop]
    for (uint p = 0u; p < quarter_second; ++p) {
        float unit[4];
        [loop]
        for (uint c = 0u; c < 4u; ++c) {
            uint row = second_base + (p * 4u + c) * quarter_first;
            float s = 0.0f;
            [loop]
            for (uint k = 0u; k < quarter_first; ++k) s += dot(MaskWeights[row + k], first[k]);
            unit[c] = s;
        }
        second[p] = max(MaskWeights[bias_second + p] + float4(unit[0], unit[1], unit[2], unit[3]), 0.0f);
    }
    uint last = bias_second + quarter_second;
    float out_logit = MaskWeights[last + quarter_second].x;
    [loop]
    for (uint k = 0u; k < quarter_second; ++k) out_logit += dot(MaskWeights[last + k], second[k]);
    return Sigmoid(out_logit);
}

float3 BandColour(int2 pixel) {
    pixel = clamp(pixel, int2(0, 0), int2(int(band_width) - 1, int(band_height) - 1));
    return saturate(DisplayBand.Load(int3(pixel, 0)).rgb);
}

// One mask: its lo and hi planes, its six feature planes, and its own small network.
float Opacity(int2 pixel, uint4 cell, float4 blend, uint lo_plane, uint hi_plane, uint feature_plane, uint weights_base) {
    uint lo_base = lo_plane * MAP_CELLS;
    uint hi_base = hi_plane * MAP_CELLS;
    float4 lo_cells = float4(CoarseMaps[lo_base + cell.x], CoarseMaps[lo_base + cell.y],
                             CoarseMaps[lo_base + cell.z], CoarseMaps[lo_base + cell.w]);
    float4 hi_cells = float4(CoarseMaps[hi_base + cell.x], CoarseMaps[hi_base + cell.y],
                             CoarseMaps[hi_base + cell.z], CoarseMaps[hi_base + cell.w]);
    float low = Sigmoid(min(min(lo_cells.x, lo_cells.y), min(lo_cells.z, lo_cells.w)));
    float high = max(Sigmoid(max(max(hi_cells.x, hi_cells.y), max(hi_cells.z, hi_cells.w))), low);
    if (high < skip) return 0.0f;
    if (high - low <= 0.5f / 255.0f) return low;

    float values[INPUT_ROWS * 4];
    float3 centre = BandColour(pixel);
    values[0] = centre.r;
    values[1] = centre.g;
    values[2] = centre.b;
    uint n = 3u;
    uint radii[4] = {1u, 2u, radius_third, radius_fourth};
    [loop]
    for (uint r = 0u; r < 4u; ++r) {
        int d = int(radii[r]);
        int2 steps[4] = {int2(-d, 0), int2(d, 0), int2(0, -d), int2(0, d)};
        [loop]
        for (uint t = 0u; t < 4u; ++t) {
            float3 other = BandColour(pixel + steps[t]) - centre;
            values[n++] = other.r;
            values[n++] = other.g;
            values[n++] = other.b;
        }
    }
    values[n++] = clamp(dot(lo_cells, blend), -8.0f, 8.0f) * 0.25f;
    values[n++] = clamp(dot(hi_cells, blend), -8.0f, 8.0f) * 0.25f;
    [loop]
    for (uint f = 0u; f < FEATURES; ++f) {
        uint base = (feature_plane + f) * MAP_CELLS;
        values[n++] = dot(float4(CoarseMaps[base + cell.x], CoarseMaps[base + cell.y],
                                 CoarseMaps[base + cell.z], CoarseMaps[base + cell.w]), blend);
    }
    values[n] = 0.0f;
    float4 inputs[INPUT_ROWS];
    [loop]
    for (uint i = 0u; i < INPUT_ROWS; ++i) {
        inputs[i] = float4(values[i * 4u], values[i * 4u + 1u], values[i * 4u + 2u], values[i * 4u + 3u]);
    }
    return low + (high - low) * SmallNetwork(inputs, weights_base);
}

[numthreads(TEXT_MASK_TILE, TEXT_MASK_TILE, 1)]
void main_cs(uint3 id : SV_DispatchThreadID) {
    if (id.x >= band_width || id.y >= band_height) return;
    // The cell grid lies over the band with cell centres at half positions, as the network's
    // input was averaged from it.
    float gx = (float(id.x) + 0.5f) * float(MAP_WIDTH) / float(band_width) - 0.5f;
    float gy = (float(id.y) + 0.5f) * float(MAP_HEIGHT) / float(band_height) - 0.5f;
    int x0 = int(floor(gx));
    int y0 = int(floor(gy));
    float fx = gx - float(x0);
    float fy = gy - float(y0);
    uint xa = uint(clamp(x0, 0, MAP_WIDTH - 1));
    uint xb = uint(clamp(x0 + 1, 0, MAP_WIDTH - 1));
    uint ya = uint(clamp(y0, 0, MAP_HEIGHT - 1));
    uint yb = uint(clamp(y0 + 1, 0, MAP_HEIGHT - 1));
    uint4 cell = uint4(ya * MAP_WIDTH + xa, ya * MAP_WIDTH + xb, yb * MAP_WIDTH + xa, yb * MAP_WIDTH + xb);
    float4 blend = float4((1.0f - fx) * (1.0f - fy), fx * (1.0f - fy), (1.0f - fx) * fy, fx * fy);
    int2 pixel = int2(id.xy);
    // Eight bits each, then the greater. A pixel is protected at the cutoff or above; nothing
    // else decides it. The matte also says which of the two protects it. Away from the corners the logo's H is under `skip` and costs eight reads.
    uint text = uint(round(saturate(Opacity(pixel, cell, blend, 1u, 2u, 3u, 0u)) * 255.0f));
    uint logo = uint(round(saturate(Opacity(pixel, cell, blend, 9u, 10u, 11u, HeadRows())) * 255.0f));
    uint alpha = max(text, logo);
    TextAlpha8[id.xy] = alpha;
    // The plane is chosen by the text alone (owner 12-02); a pixel the logo alone protects shares it.
    TextMatte[id.xy] = text >= TEXT_MASK_CUTOFF_ALPHA8 ? TEXT_MATTE_TEXT :
        logo >= TEXT_MASK_CUTOFF_ALPHA8 ? TEXT_MATTE_LOGO : 0u;
}
