#ifndef HOST_SBS_TEXT_GROUPS_COMMON_HLSL
#define HOST_SBS_TEXT_GROUPS_COMMON_HLSL

// What the passes of src/host_sbs/text_groups.h share: their constants, the two buffers that hold
// their lists and tables, and the way from a pixel of the analysed picture to its cell of the depth
// field. Include sbs_reprojection_v2_common.hlsl first.
//
// A text is a group of letters that stand close together. It is only its ink: the space between
// letters and rows is never part of it.

cbuffer Layout : register(b0) {
    uint2 Picture;           // pixels of the analysed picture
    uint2 Blocks;            // blocks of 4 x 4 cells in the whole depth field
    uint2 Origin;            // the picture's first cell in the field
    uint2 Extent;            // the picture's cells
    uint2 Clock;             // when the picture was observed: microseconds, low and high word
    uint MinimumDepthCells;  // a group that covers fewer cells is no text
    // Where the parts of Store begin. The letters come first, one bit per pixel in rows of Columns()
    // words, then the holes in the same form.
    uint HolesAt;
    uint BlocksAt;           // BLOCK_WORDS per block
    uint TextsAt;            // TEXT_WORDS per text, in the order they were found
    uint OrderAt;            // the text that has a number
    uint KeysAt;             // the scene's shift under every letter pixel, text after text
    uint ChunksAt;           // CHUNK_WORDS per 4096 keys
    uint TilesAt;            // tiles of the picture: a state per tile, then the list of those with work
    uint MemoryTilesAt;      // the same for tiles of the memory
    uint MapTilesAt;         // the same for tiles of the letter map
};

RWTexture2D<uint> Groups : register(u1);    // per block the text's label: its root block's index + 1
RWTexture2D<uint> Coverage : register(u2);  // per block one bit for every cell with ink
RWByteAddressBuffer Work : register(u3);    // sizes of dispatches, three words each
RWBuffer<uint> Store : register(u4);
RWBuffer<uint> Table : register(u5);        // the memory of the texts, STEP_... and what follows

// ---- Store: blocks, texts and tiles ----

#define BLOCK_WORDS 4u
#define BLOCK_PIXELS 0u  // letter pixels in the block
#define BLOCK_OFFSET 1u  // where its keys begin inside its text's keys
#define BLOCK_TOTAL 2u   // in the root block: letter pixels of the whole text
#define BLOCK_TEXT 3u    // in the root block: which text it is, then the text's number + 1

#define TEXT_WORDS 17u
#define TEXT_LABEL 0u
#define TEXT_CELLS 1u    // covered cells
#define TEXT_START 2u    // its first key
#define TEXT_END 3u
#define TEXT_CHUNK 4u    // its first chunk
#define TEXT_UNUSABLE 5u // the scene's shift under it is not a number, or beyond the limit
#define TEXT_BOX 6u      // left, top, right, bottom letter pixel
#define TEXT_MOVE 10u    // sums of the scene's own move, across and down, MOVE_UNIT per share
#define TEXT_DIGIT 12u   // which digit of the two wanted keys is looked for
#define TEXT_KEYS 13u    // the 5 % and the 95 % key
#define TEXT_RANKS 15u   // how many keys of the same beginning come before them

#define CHUNK_KEYS 4096u
#define CHUNK_WORDS 513u  // its text, then a histogram of 256 for each of the two keys
#define MOVE_UNIT 1073741824.0f

#define TILE_LETTERS 1u   // letters are here now, or close by
#define TILE_WRITTEN 2u   // something is still here from the last picture

uint BlockAt(uint2 block) { return BlocksAt + BLOCK_WORDS * (block.x + block.y * Blocks.x); }
uint RootAt(uint label) { return BlocksAt + BLOCK_WORDS * (label - 1u); }
uint TextAt(uint text) { return TextsAt + TEXT_WORDS * text; }
uint ChunkAt(uint chunk) { return ChunksAt + CHUNK_WORDS * chunk; }

uint Columns() { return (Picture.x + 31u) / 32u; }
uint LettersAt(uint column, uint y) { return y * Columns() + column; }
bool IsLetter(uint2 pixel) {
    return all(pixel < Picture) && (Store[LettersAt(pixel.x >> 5u, pixel.y)] >> (pixel.x & 31u) & 1u);
}
// The bits of one word of a row that lie in [from, to).
uint Span(uint from, uint to, uint column) {
    uint first = max(from, 32u * column) - 32u * column;
    uint end = clamp(to, 32u * column, 32u * column + 32u) - 32u * column;
    return first < end ? (0xffffffffu << first) & (0xffffffffu >> (32u - end)) : 0u;
}

// ---- Sizes that follow the picture's height ----

// A 540th and a 1080th of the height in whole pixels. The first is one point of the memory and also
// how far a letter's edge reaches beyond its mask, the second is the unit of everything finer.
uint Point() { return max(1u, (Picture.y + 270u) / 540u); }
uint Fine() { return max(1u, (Picture.y + 540u) / 1080u); }
// Letters are taken out of the picture this far around their mask, beyond their own soft edge.
uint HoleReach() { return Point() + Fine() + 1u; }

#define TILE 32u         // pixels of the picture and texels of the letter map
#define MEMORY_TILE 16u  // points of the memory
uint2 TileGrid() { return (Picture + TILE - 1u) / TILE; }
uint2 MemoryGrid() { return ((Picture + Point() - 1u) / Point() + MEMORY_TILE - 1u) / MEMORY_TILE; }
uint2 MapEye() { return (Picture + LETTER_MAP_STEP - 1u) / LETTER_MAP_STEP; }  // texels of one eye
uint2 MapGrid() { return (MapEye() * uint2(1u, 2u) + TILE - 1u) / TILE; }

// ---- Pixels and cells ----

// The first pixel whose centre lies at or beyond an edge between cells. Every pixel belongs to
// exactly one cell; cells outside the picture get none.
uint2 FirstPixel(uint2 edge) {
    uint2 relative = min(max(edge, Origin) - Origin, Extent);
    return (2u * relative * Picture + Extent - 1u) / (2u * Extent);
}

// The number + 1 of the text this letter pixel belongs to, 0 for a text that is not shown.
// Valid once order_main has numbered them.
uint TextNumber(uint2 pixel) {
    uint label = Groups[(Origin + (2u * pixel + 1u) * Extent / (2u * Picture)) / 4u];
    return label ? Store[RootAt(label) + BLOCK_TEXT] : 0u;
}

// ---- Table: the texts of a moment ago ----

#define TABLE_TEXTS 255u  // a point of the memory has 8 bits for the text; further texts are only drawn

#define STEP_STARTED 0u   // something was seen before
#define STEP_CLOCK 1u     // when, two words
#define STEP_CUTS 3u      // the depth state's count of cuts and of pictures then
#define STEP_PICTURES 4u
#define STEP_SETTING 5u   // in front + behind, behind, window
#define STEP_COUNT 8u     // texts in ENTRIES_NOW
#define STEP_SHOWN 9u     // from here on for this picture only: its letters may be shown
#define STEP_BEFORE 10u   // texts in ENTRIES_BEFORE
#define STEP_CUT 11u
#define STEP_SECONDS 12u
#define STEP_NEAR 13u     // the share of a way forward and back that is done in this time
#define STEP_AWAY 14u
#define STEP_FOUND 15u    // texts found
#define STEP_TEXTS 16u    // texts that can be shown

#define ENTRY_WORDS 12u
#define ENTRY_POINTS 0u   // points of the memory that were letters
#define ENTRY_MOST 1u     // the most it ever had
#define ENTRY_DEPTH 2u    // shift per eye, share of the width
#define ENTRY_MOVE 3u     // across, down: shares of the width and the height
#define ENTRY_STOOD 5u    // seconds in the same place
#define ENTRY_GONE 6u     // seconds since it was seen
#define ENTRY_COMING 7u   // it is on its way forward
#define ENTRY_BOX 8u      // left, top, right, bottom letter pixel

#define ENTRIES_NOW 17u
#define ENTRIES_BEFORE (ENTRIES_NOW + ENTRY_WORDS * TABLE_TEXTS)
#define FATES_AT (ENTRIES_BEFORE + ENTRY_WORDS * TABLE_TEXTS)  // per text before: taken, then its number + 1 now
#define POINTS_AT (FATES_AT + TABLE_TEXTS)                     // per text now: its points
#define PAIRS_AT (POINTS_AT + TABLE_TEXTS)                     // per text now and before: shared points, and those with their colour kept

uint PairAt(uint now, uint before) { return PAIRS_AT + 2u * (now * TABLE_TEXTS + before); }

#endif
