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
// Pixels along a side of one thread group of the mask pass and of the count pass.
TEXT_PROTECTION_CONSTANT TEXT_MASK_TILE = 8u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_TILE = 16u;

// Where an observation's mask comes from: the mask network's maps over the picture's bottom
// band, or a mask the host is given for the rows its text is in.
TEXT_PROTECTION_CONSTANT TEXT_SOURCE_NETWORK = 0u;
TEXT_PROTECTION_CONSTANT TEXT_SOURCE_GIVEN = 1u;

// A given mask's record of its stretches: one cell of this many words for each block of columns
// of each row, up to these many rows and blocks, then one word for the text as a whole.
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_CELL_WORDS = 3u;
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_BLOCK_COLUMNS = 64u;
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_BLOCK_LIMIT = 64u;
TEXT_PROTECTION_CONSTANT TEXT_GIVEN_ROW_LIMIT = 4096u;

// The step record begin_main writes: the state and the reason, then the thread groups of the
// mask pass and of the count pass as indirect arguments.
TEXT_PROTECTION_CONSTANT TEXT_STEP_BYTES = 48u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_UNAVAILABLE = 0u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_CURRENT = 1u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_MASK_ARGUMENTS = 16u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_COUNT_ARGUMENTS = 32u;

// The counts: covered, invalid, then one bucket per plane level and one above the last. The
// last level of the widest source the contract admits (5120 pixels) is 205.
TEXT_PROTECTION_CONSTANT TEXT_COUNT_WORDS = 209u;

#endif
