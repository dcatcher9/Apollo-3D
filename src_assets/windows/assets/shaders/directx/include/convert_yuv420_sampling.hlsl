// Shared with video::chroma_sampling_t. The VS consumes the first two words.
// Only aligned, unrotated, 1:1 sources have an extent. A packed Host SBS
// image additionally supplies its per-eye width.
cbuffer chroma_sampling_cbuffer : register(b2) {
    float2 chroma_subsample_offset;
    uint chroma_source_width;
    uint chroma_source_height;
    uint packed_eye_width;
    uint3 chroma_sampling_padding;
};
