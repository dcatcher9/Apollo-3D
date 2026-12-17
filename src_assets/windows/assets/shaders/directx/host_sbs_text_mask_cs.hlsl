// The native half of the text mask model: one protection opacity per pixel of the band.
//
// The network (the band reduced to its input, two planes that size out) gives per cell
//   plane 0   the probability that the cell is text (letters, and the logos and icons with them)
//   plane 1   the probability that it is a line or a decoration, where that is the likelier half;
//             0 elsewhere
// For a native pixel each answer is enlarged to the band: the four cells around the pixel blended
// by its place among their centres, as the model's own scoring enlarges it. Each is rounded to
// eight bits and the protection is the greater of the two. One opacity and one matte leave the
// pass.

#include "include/depth_coordinate_v2_contract.generated.hlsl"
#include "include/host_sbs_text_protection_layout.hlsl"

StructuredBuffer<float> Answers : register(t0); // 2 x map_height x map_width, plane after plane
RWTexture2D<uint> TextAlpha8 : register(u0);    // the protection opacity, 0 to 255
RWTexture2D<uint> TextMatte : register(u1);     // 1 protected as text, 2 only as a line, else 0

cbuffer TextMaskConstants : register(b0) {
    uint band_width;
    uint band_height;
    uint map_width;   // the network's planes: the size of its picture of this band
    uint map_height;
};

uint Enlarged(uint plane, uint4 cell, float4 blend) {
    uint base = plane * map_width * map_height;
    float value = dot(float4(Answers[base + cell.x], Answers[base + cell.y],
                             Answers[base + cell.z], Answers[base + cell.w]), blend);
    return uint(round(saturate(value) * 255.0f));
}

[numthreads(TEXT_MASK_TILE, TEXT_MASK_TILE, 1)]
void main_cs(uint3 id : SV_DispatchThreadID) {
    if (id.x >= band_width || id.y >= band_height) return;
    // The cell grid lies over the band with cell centres at half positions, as the network's
    // input was averaged from it; the band's width and its height each map to the grid on their
    // own.
    float gx = (float(id.x) + 0.5f) * float(map_width) / float(band_width) - 0.5f;
    float gy = (float(id.y) + 0.5f) * float(map_height) / float(band_height) - 0.5f;
    int x0 = int(floor(gx));
    int y0 = int(floor(gy));
    float fx = gx - float(x0);
    float fy = gy - float(y0);
    uint xa = uint(clamp(x0, 0, int(map_width) - 1));
    uint xb = uint(clamp(x0 + 1, 0, int(map_width) - 1));
    uint ya = uint(clamp(y0, 0, int(map_height) - 1));
    uint yb = uint(clamp(y0 + 1, 0, int(map_height) - 1));
    uint4 cell = uint4(ya * map_width + xa, ya * map_width + xb, yb * map_width + xa, yb * map_width + xb);
    float4 blend = float4((1.0f - fx) * (1.0f - fy), fx * (1.0f - fy), (1.0f - fx) * fy, fx * fy);
    // A pixel is protected at the cutoff or above; nothing else decides it. The matte also says
    // which of the two protects it: the plane is chosen by the text alone (owner 12-02), and a
    // pixel only a line protects shares it.
    uint text = Enlarged(0u, cell, blend);
    uint lines = Enlarged(1u, cell, blend);
    uint alphaWidth, alphaHeight;
    TextAlpha8.GetDimensions(alphaWidth, alphaHeight);
    if (alphaWidth) TextAlpha8[id.xy] = max(text, lines);
    TextMatte[id.xy] = text >= TEXT_MASK_CUTOFF_ALPHA8 ? TEXT_MATTE_TEXT :
        lines >= TEXT_MASK_CUTOFF_ALPHA8 ? TEXT_MATTE_LOGO : 0u;
}
