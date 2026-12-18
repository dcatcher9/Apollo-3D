// SPDX-License-Identifier: GPL-3.0-only
// The numbers the text protection's passes and the host both need, in one place.
//
// This file is written in what HLSL and C++ have in common. The shaders include it as it is.
// src/host_sbs_text_mask_gpu.h includes it with TEXT_PROTECTION_CONSTANT naming a C++ constant,
// so neither side keeps a copy that could drift.
#ifndef SUNSHINE_HOST_SBS_TEXT_PROTECTION_LAYOUT_HLSL
#define SUNSHINE_HOST_SBS_TEXT_PROTECTION_LAYOUT_HLSL

#ifndef TEXT_PROTECTION_CONSTANT
#define TEXT_PROTECTION_CONSTANT static const uint
#endif

// A band pixel is protected when its opacity, 0 to 255, is this or more.
TEXT_PROTECTION_CONSTANT TEXT_MASK_CUTOFF_ALPHA8 = 38u;
// Both text and corner logos participate in grouping.
TEXT_PROTECTION_CONSTANT TEXT_MATTE_TEXT = 1u;
TEXT_PROTECTION_CONSTANT TEXT_MATTE_LOGO = 2u;
TEXT_PROTECTION_CONSTANT TEXT_MASK_TILE = 8u;

// Where an observation's mask comes from: the mask network's maps over the whole picture, or a
// mask the host is given for the rows its text is in.
TEXT_PROTECTION_CONSTANT TEXT_SOURCE_NETWORK = 0u;
TEXT_PROTECTION_CONSTANT TEXT_SOURCE_GIVEN = 1u;

// A given mask's record of its stretches: one cell of this many words for each block of columns
// of each row, up to these many rows and blocks, then one word for the text as a whole.
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_CELL_WORDS = 3u;
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_BLOCK_COLUMNS = 64u;
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_BLOCK_LIMIT = 64u;
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_ROW_LIMIT = 4096u;
// The words of a given mask's verdict on its text as a whole: the texels judged, the sum of what
// the picture holds of the text, the sum of what the text would do, and 1 when the matte has ink.
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_VERDICT_JUDGED = 0u;
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_VERDICT_THERE = 1u;
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_VERDICT_WOULD = 2u;
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_VERDICT_INK = 3u;

// Step status followed by mask dispatch arguments.
TEXT_PROTECTION_CONSTANT TEXT_STEP_BYTES = 32u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_UNAVAILABLE = 0u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_CURRENT = 1u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_MASK_ARGUMENTS = 16u;

// The words of the text identity record the identity pass writes and the draw checks. The word
// count, the matte-valid word (23) and the first reserved word are in the generated contract
// (V2_TEXT_IDENTITY_*); word 3 and words 14 and 15 are written zero.
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_SCHEMA_WORD = 0u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_TAG_WORD = 1u;
// 1 when the mask is of this observation and can be used.
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_CURRENT_WORD = 2u;
// The source frame, then the analysis generation; the end is one past the four words.
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_FRAME_LOW_WORD = 4u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_FRAME_HIGH_WORD = 5u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_GENERATION_LOW_WORD = 6u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_GENERATION_HIGH_WORD = 7u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_FRAME_END_WORD = 8u;
// The analysed picture, and the rows of it the matte covers.
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_SOURCE_WIDTH_WORD = 8u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_SOURCE_HEIGHT_WORD = 9u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_BAND_TOP_WORD = 10u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_BAND_HEIGHT_WORD = 11u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_FIELD_WIDTH_WORD = 12u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_FIELD_HEIGHT_WORD = 13u;
// The picture's cells in the field, half open; the end is one past the four words.
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_CONTENT_LEFT_WORD = 16u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_CONTENT_TOP_WORD = 17u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_CONTENT_RIGHT_WORD = 18u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_CONTENT_BOTTOM_WORD = 19u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_CONTENT_END_WORD = 20u;
// The clock of the scene state the draw binds the mask to.
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_SCENE_CLOCK_LOW_WORD = 20u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_SCENE_CLOCK_HIGH_WORD = 21u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_RECIPE_WORD = 22u;
// The observation's own source time.
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_OBSERVATION_LOW_WORD = 24u;
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_OBSERVATION_HIGH_WORD = 25u;
// 1 when the scene state is valid for this root.
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_SCENE_READY_WORD = 26u;
// A given mask's TEXT_GIVEN_VERDICT_INK; 0 for the network's mask.
TEXT_PROTECTION_CONSTANT TEXT_IDENTITY_GIVEN_INK_WORD = 27u;

#endif
