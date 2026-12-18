#ifndef HOST_SBS_ROOT_RECEIPT_LAYOUT_HLSL
#define HOST_SBS_ROOT_RECEIPT_LAYOUT_HLSL

// The root receipt is the 256-byte record of one depth root. The detector publishes the request
// (RQST) and its proposal (PROP) in it, the CUDA conditional graph replaces the proposal with the
// receipt (CBRG) of the branch that ran, and the finalizer adds the argument and proof records.
// The cookies tell a current record from a stale or torn one. This file is the one home of the
// cookies, tags and byte offsets for the shaders; C++ mirrors the values in
// `src/video_depth_estimator.h` (`near_identical_*`) and `src/cuda_conditional_graph.h`.
// Defines only: including it adds no globals to a shader.

#define NEAR_IDENTICAL_DECISION_COOKIE 0xD1EC15A5u
#define NEAR_IDENTICAL_TOKEN_LOW_COOKIE 0xA3756C91u
#define NEAR_IDENTICAL_TOKEN_HIGH_COOKIE 0x5C8A936Eu
#define NEAR_IDENTICAL_WORK_FLAGS_COOKIE 0x6F435257u
#define NEAR_IDENTICAL_RECEIPT_MAGIC 0x47524243u
#define NEAR_IDENTICAL_REQUEST_MAGIC 0x54535152u
#define NEAR_IDENTICAL_OPTIONAL_RECEIPT_MAGIC 0x52434F4Fu

// Byte offsets of the record's words.
#define NEAR_IDENTICAL_DECISION_OFFSET 0u
#define NEAR_IDENTICAL_DECISION_COOKIE_OFFSET 4u
#define NEAR_IDENTICAL_DECISION_TOKEN_LOW_OFFSET 8u
#define NEAR_IDENTICAL_DECISION_TOKEN_HIGH_OFFSET 12u
#define NEAR_IDENTICAL_DECISION_TOKEN_LOW_COOKIE_OFFSET 16u
#define NEAR_IDENTICAL_DECISION_TOKEN_HIGH_COOKIE_OFFSET 20u
#define NEAR_IDENTICAL_DECISION_MAGIC_OFFSET 24u
// Zero, or NEAR_IDENTICAL_OPTIONAL_RECEIPT_MAGIC when the text mask network ran for this root.
#define NEAR_IDENTICAL_DECISION_RESERVED_OFFSET 28u
#define NEAR_IDENTICAL_REQUEST_TOKEN_LOW_OFFSET 32u
#define NEAR_IDENTICAL_REQUEST_TOKEN_HIGH_OFFSET 36u
#define NEAR_IDENTICAL_REQUEST_TOKEN_LOW_COOKIE_OFFSET 40u
#define NEAR_IDENTICAL_REQUEST_TOKEN_HIGH_COOKIE_OFFSET 44u
#define NEAR_IDENTICAL_REQUEST_MAGIC_OFFSET 48u
#define NEAR_IDENTICAL_REQUEST_WORK_FLAGS_OFFSET 52u
#define NEAR_IDENTICAL_REQUEST_WORK_FLAGS_COOKIE_OFFSET 56u
#define NEAR_IDENTICAL_REQUEST_RESERVED_OFFSET 60u
// Argument records the finalizer writes for the passes that follow the root.
#define NEAR_IDENTICAL_INFER_REDUCE_OFFSET 64u
#define NEAR_IDENTICAL_INFER_ONE_OFFSET 80u
#define NEAR_IDENTICAL_INFER_GRID16_OFFSET 96u
#define NEAR_IDENTICAL_INFER_COLUMNS_OFFSET 128u
#define NEAR_IDENTICAL_INFER_ROWS_OFFSET 144u
#define NEAR_IDENTICAL_REUSE_GRID16_OFFSET 160u
// Bytes 176..207 are reserved. The finalizer publishes them as zero for every root.
#define NEAR_IDENTICAL_RESERVED_176_OFFSET 176u
#define NEAR_IDENTICAL_RESERVED_192_OFFSET 192u
// Proof records: the mask network ran (208), an observation completed without it (224), an
// observation completed (240).
#define NEAR_IDENTICAL_OPTIONAL_ONE_OFFSET 208u
#define NEAR_IDENTICAL_SUBTITLE_RECORD_ONE_OFFSET 224u
#define NEAR_IDENTICAL_OBSERVATION_ONE_OFFSET 240u

#endif
