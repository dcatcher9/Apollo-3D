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
// The matte's values (owner, 2 December 2026: the plane is chosen by the text alone; a corner logo shares it):
// a pixel protected as text, a pixel protected only as a corner logo, and none.
TEXT_PROTECTION_CONSTANT TEXT_MATTE_TEXT = 1u;
TEXT_PROTECTION_CONSTANT TEXT_MATTE_LOGO = 2u;
// Pixels along a side of one thread group of the mask pass and of the count pass.
TEXT_PROTECTION_CONSTANT TEXT_MASK_TILE = 8u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_TILE = 16u;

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

// The step record begin_main writes: the state and the reason, then the thread groups of the
// mask pass and of the count pass as indirect arguments.
TEXT_PROTECTION_CONSTANT TEXT_STEP_BYTES = 48u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_UNAVAILABLE = 0u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_CURRENT = 1u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_MASK_ARGUMENTS = 16u;
TEXT_PROTECTION_CONSTANT TEXT_STEP_COUNT_ARGUMENTS = 32u;

// The counts: the text pixels (covered, invalid, then one bucket per plane level and one above the
// last; the last level of the widest source the contract admits, 5120 pixels, is 205). Then the
// text pixels within a pixel of a text pixel of the previous observation's matte, a word begin_main
// sets when the kept matte is not of this observation's band (so none of it counts), the previous
// matte's text pixels within a pixel of a text pixel of this observation, and the previous matte's
// text pixels. Then the same covered, invalid and buckets for the pixels protected only as a logo:
// they choose the plane only when the observation has no text. Last, the three line comparisons for
// those logo pixels, which tell a new line only when neither observation has text.
TEXT_PROTECTION_CONSTANT TEXT_COUNT_BUCKETS = 207u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_LOGO = 213u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_SAME = 209u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_FRESH = 210u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_KEPT = 211u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_PREVIOUS = 212u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_LOGO_SAME = 422u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_LOGO_KEPT = 423u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_LOGO_PREVIOUS = 424u;
TEXT_PROTECTION_CONSTANT TEXT_COUNT_WORDS = 425u;

// The previous observation's matte, kept by the count pass: one word for each 16 pixels of a
// band row (one count group's row), its low 16 bits the text pixels and its high 16 bits the pixels
// only a logo protects, for the widest and tallest band the contract admits (5120 pixels). Then four
// words naming the band it is of: the source width, the band's top and height, and the mask's source
// plus one (so a cleared record names none).
TEXT_PROTECTION_CONSTANT TEXT_LAST_MATTE_ROW_WORDS = 320u;
TEXT_PROTECTION_CONSTANT TEXT_LAST_MATTE_WORDS = 1638400u;
TEXT_PROTECTION_CONSTANT TEXT_LAST_MATTE_KEY = 1638400u;
TEXT_PROTECTION_CONSTANT TEXT_LAST_MATTE_BUFFER_WORDS = 1638404u;

// A new line (owner, 2 December 2026) takes its plane at once, as text that appears does: less
// than this many tenths of its text pixels lie within a pixel of a text pixel of the previous
// observation, or less than this many tenths of the previous observation's lie within a pixel of one
// of its own (both ways: a line that replaces a longer one in its place is new as well). Only when
// neither has text are the logo's pixels compared. Text at or above it both ways keeps following its
// plane.
TEXT_PROTECTION_CONSTANT TEXT_SAME_LINE_TENTHS = 7u;

#endif
