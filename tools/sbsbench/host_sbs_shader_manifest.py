"""Generated Host SBS shader closure registry; do not edit by hand."""

from __future__ import annotations

from dataclasses import dataclass
from functools import lru_cache
from typing import Dict, Optional, Tuple

MANIFEST_SCHEMA = 1
SOURCE_CLOSURE_SCHEMA = 2
SHADER_COMPILE_FLAGS = 0x00008800
SOURCE_MACRO_COUNT = 0


@dataclass(frozen=True)
class ShaderSpec:
    source_file: str
    source_entrypoint: str
    source_target: str


@dataclass(frozen=True)
class ClosureGroup:
    name: str
    description: str
    specs: Tuple[ShaderSpec, ...]
    root: str
    pinned_source_closure_sha256: Optional[str]

    @property
    def source_closure_sha256(self) -> str:
        """The checked-in pin, or the closure of the current shader sources."""
        if self.pinned_source_closure_sha256 is not None:
            return self.pinned_source_closure_sha256
        return _source_closure(self)


@lru_cache(maxsize=None)
def _source_closure(group: ClosureGroup) -> str:
    try:
        from . import generate_host_sbs_shader_manifest as generator
    except ImportError:
        import generate_host_sbs_shader_manifest as generator
    return generator.shader_source_closure_sha256(
        generator.SHADER_ROOT / group.root,
        tuple((spec.source_file, spec.source_entrypoint, spec.source_target)
              for spec in group.specs),
        shader_compile_flags=SHADER_COMPILE_FLAGS,
    )


BUFFER_TO_TEX = ShaderSpec(
    source_file="buffer_to_tex_cs.hlsl",
    source_entrypoint="domain_main",
    source_target="cs_5_0",
)
BUFFER_TO_TEX_PAD = ShaderSpec(
    source_file="buffer_to_tex_cs.hlsl",
    source_entrypoint="domain_pad_main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_MOMENTS = ShaderSpec(
    source_file="depth_coordinate_v2_moments_cs.hlsl",
    source_entrypoint="domain_main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_FRAME_RESOLVE = ShaderSpec(
    source_file="depth_coordinate_v2_frame_resolve_cs.hlsl",
    source_entrypoint="main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_HISTOGRAM = ShaderSpec(
    source_file="depth_coordinate_v2_histogram_cs.hlsl",
    source_entrypoint="domain_main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_QUANTILES = ShaderSpec(
    source_file="depth_coordinate_v2_quantiles_cs.hlsl",
    source_entrypoint="main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_PUBLISH = ShaderSpec(
    source_file="depth_coordinate_v2_quantiles_cs.hlsl",
    source_entrypoint="publish_main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_PAD = ShaderSpec(
    source_file="depth_coordinate_v2_state_resolve_cs.hlsl",
    source_entrypoint="pad_main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_STATE_RESOLVE = ShaderSpec(
    source_file="depth_coordinate_v2_state_resolve_cs.hlsl",
    source_entrypoint="main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_MAP = ShaderSpec(
    source_file="depth_coordinate_v2_map_cs.hlsl",
    source_entrypoint="domain_main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_MAP_COMPACT = ShaderSpec(
    source_file="depth_coordinate_v2_map_cs.hlsl",
    source_entrypoint="compact_domain_main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_COORDINATE_DIAGNOSTIC = ShaderSpec(
    source_file="depth_coordinate_v2_map_cs.hlsl",
    source_entrypoint="domain_coordinate_main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_RELIEF = ShaderSpec(
    source_file="depth_coordinate_v2_relief_cs.hlsl",
    source_entrypoint="main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_VERTICAL_LIMIT = ShaderSpec(
    source_file="depth_coordinate_v2_vertical_limit_cs.hlsl",
    source_entrypoint="main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_LIMIT = ShaderSpec(
    source_file="depth_coordinate_v2_limit_cs.hlsl",
    source_entrypoint="main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_VERTICAL_LIMIT_COMPACT = ShaderSpec(
    source_file="depth_coordinate_v2_vertical_limit_cs.hlsl",
    source_entrypoint="compact_main",
    source_target="cs_5_0",
)
DEPTH_COORDINATE_V2_LIMIT_COMPACT = ShaderSpec(
    source_file="depth_coordinate_v2_limit_cs.hlsl",
    source_entrypoint="compact_main",
    source_target="cs_5_0",
)
HOST_SBS_TEXT_MASK_PREPROCESS = ShaderSpec(
    source_file="host_sbs_text_mask_preprocess_cs.hlsl",
    source_entrypoint="main",
    source_target="cs_5_0",
)
HOST_SBS_TEXT_IDENTITY = ShaderSpec(
    source_file="host_sbs_text_identity_cs.hlsl",
    source_entrypoint="begin_main",
    source_target="cs_5_0",
)
HOST_SBS_TEXT_MASK_RESOLVE = ShaderSpec(
    source_file="host_sbs_text_mask_cs.hlsl",
    source_entrypoint="main_cs",
    source_target="cs_5_0",
)
HOST_SBS_NEAR_IDENTICAL_FUSED_PREPROCESS = ShaderSpec(
    source_file="rgb_to_nchw_near_identical_cs.hlsl",
    source_entrypoint="fused_domain_main",
    source_target="cs_5_0",
)
HOST_SBS_NEAR_IDENTICAL_TILED_PREPROCESS = ShaderSpec(
    source_file="rgb_to_nchw_near_identical_cs.hlsl",
    source_entrypoint="fused_tiled_domain_main",
    source_target="cs_5_0",
)
HOST_SBS_NEAR_IDENTICAL_RESOLVE = ShaderSpec(
    source_file="host_sbs_near_identical_detector_cs.hlsl",
    source_entrypoint="resolve_main",
    source_target="cs_5_0",
)
HOST_SBS_NEAR_IDENTICAL_FINALIZE = ShaderSpec(
    source_file="host_sbs_near_identical_detector_cs.hlsl",
    source_entrypoint="finalize_main",
    source_target="cs_5_0",
)
HOST_SBS_NEAR_IDENTICAL_REUSE_DEPTH = ShaderSpec(
    source_file="host_sbs_near_identical_detector_cs.hlsl",
    source_entrypoint="reuse_depth_main",
    source_target="cs_5_0",
)
HOST_SBS_GPU_TRACE = ShaderSpec(
    source_file="host_sbs_gpu_trace_cs.hlsl",
    source_entrypoint="main",
    source_target="cs_5_0",
)
PARALLAX_V2_LIVE_RENDERER = ShaderSpec(
    source_file="sbs_reprojection_v2_live_ps.hlsl",
    source_entrypoint="main_ps",
    source_target="ps_5_0",
)
PARALLAX_V2_P010_Y_RENDERER = ShaderSpec(
    source_file="sbs_reprojection_v2_p010_y_ps.hlsl",
    source_entrypoint="main_p010_y_ps",
    source_target="ps_5_0",
)
PARALLAX_V2_LIVE_MAPPING = ShaderSpec(
    source_file="sbs_reprojection_v2_diagnostics_ps.hlsl",
    source_entrypoint="mapping_ps",
    source_target="ps_5_0",
)
PARALLAX_V2_LIVE_MASK = ShaderSpec(
    source_file="sbs_reprojection_v2_diagnostics_ps.hlsl",
    source_entrypoint="mask_ps",
    source_target="ps_5_0",
)
SBS_REPROJECTION_VERTEX = ShaderSpec(
    source_file="sbs_reprojection_vs.hlsl",
    source_entrypoint="main_vs",
    source_target="vs_5_0",
)
SBS_FLAT_IDENTITY = ShaderSpec(
    source_file="sbs_flat_identity_ps.hlsl",
    source_entrypoint="main_ps",
    source_target="ps_5_0",
)
HOST_SBS_GROUP_SEED = ShaderSpec(
    source_file="host_sbs_text_groups_cs.hlsl",
    source_entrypoint="seed_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_SEED_LARGE = ShaderSpec(
    source_file="host_sbs_text_groups_cs.hlsl",
    source_entrypoint="seed_large_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_LINK = ShaderSpec(
    source_file="host_sbs_text_groups_cs.hlsl",
    source_entrypoint="link_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_FLATTEN = ShaderSpec(
    source_file="host_sbs_text_groups_cs.hlsl",
    source_entrypoint="flatten_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_FILTER = ShaderSpec(
    source_file="host_sbs_text_groups_cs.hlsl",
    source_entrypoint="filter_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_DRAW_SEED = ShaderSpec(
    source_file="host_sbs_group_planes_cs.hlsl",
    source_entrypoint="seed_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_DRAW_SEED_LARGE = ShaderSpec(
    source_file="host_sbs_group_planes_cs.hlsl",
    source_entrypoint="seed_large_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_DRAW_FLATTEN = ShaderSpec(
    source_file="host_sbs_group_planes_cs.hlsl",
    source_entrypoint="flatten_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_DRAW_FILTER = ShaderSpec(
    source_file="host_sbs_group_planes_cs.hlsl",
    source_entrypoint="filter_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_ROWS = ShaderSpec(
    source_file="host_sbs_group_planes_cs.hlsl",
    source_entrypoint="rows_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_COLLECT = ShaderSpec(
    source_file="host_sbs_group_planes_cs.hlsl",
    source_entrypoint="collect_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_HISTOGRAM = ShaderSpec(
    source_file="host_sbs_group_planes_cs.hlsl",
    source_entrypoint="histogram_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_QUANTILES = ShaderSpec(
    source_file="host_sbs_group_planes_cs.hlsl",
    source_entrypoint="quantiles_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_FIELD = ShaderSpec(
    source_file="host_sbs_group_planes_cs.hlsl",
    source_entrypoint="field_main",
    source_target="cs_5_0",
)
HOST_SBS_TEXT_GIVEN_MASK_OBSERVE = ShaderSpec(
    source_file="host_sbs_text_given_mask_cs.hlsl",
    source_entrypoint="given_observe_main",
    source_target="cs_5_0",
)
HOST_SBS_TEXT_GIVEN_MASK_JUDGE = ShaderSpec(
    source_file="host_sbs_text_given_mask_cs.hlsl",
    source_entrypoint="given_judge_main",
    source_target="cs_5_0",
)
HOST_SBS_TEXT_GIVEN_MASK_MATTE = ShaderSpec(
    source_file="host_sbs_text_given_mask_cs.hlsl",
    source_entrypoint="given_matte_main",
    source_target="cs_5_0",
)

SHADER_SPECS: Dict[str, ShaderSpec] = {
    "buffer_to_tex": BUFFER_TO_TEX,
    "buffer_to_tex_pad": BUFFER_TO_TEX_PAD,
    "depth_coordinate_v2_moments": DEPTH_COORDINATE_V2_MOMENTS,
    "depth_coordinate_v2_frame_resolve": DEPTH_COORDINATE_V2_FRAME_RESOLVE,
    "depth_coordinate_v2_histogram": DEPTH_COORDINATE_V2_HISTOGRAM,
    "depth_coordinate_v2_quantiles": DEPTH_COORDINATE_V2_QUANTILES,
    "depth_coordinate_v2_publish": DEPTH_COORDINATE_V2_PUBLISH,
    "depth_coordinate_v2_pad": DEPTH_COORDINATE_V2_PAD,
    "depth_coordinate_v2_state_resolve": DEPTH_COORDINATE_V2_STATE_RESOLVE,
    "depth_coordinate_v2_map": DEPTH_COORDINATE_V2_MAP,
    "depth_coordinate_v2_map_compact": DEPTH_COORDINATE_V2_MAP_COMPACT,
    "depth_coordinate_v2_coordinate_diagnostic": DEPTH_COORDINATE_V2_COORDINATE_DIAGNOSTIC,
    "depth_coordinate_v2_relief": DEPTH_COORDINATE_V2_RELIEF,
    "depth_coordinate_v2_vertical_limit": DEPTH_COORDINATE_V2_VERTICAL_LIMIT,
    "depth_coordinate_v2_limit": DEPTH_COORDINATE_V2_LIMIT,
    "depth_coordinate_v2_vertical_limit_compact": DEPTH_COORDINATE_V2_VERTICAL_LIMIT_COMPACT,
    "depth_coordinate_v2_limit_compact": DEPTH_COORDINATE_V2_LIMIT_COMPACT,
    "host_sbs_text_mask_preprocess": HOST_SBS_TEXT_MASK_PREPROCESS,
    "host_sbs_text_identity": HOST_SBS_TEXT_IDENTITY,
    "host_sbs_text_mask_resolve": HOST_SBS_TEXT_MASK_RESOLVE,
    "host_sbs_near_identical_fused_preprocess": HOST_SBS_NEAR_IDENTICAL_FUSED_PREPROCESS,
    "host_sbs_near_identical_tiled_preprocess": HOST_SBS_NEAR_IDENTICAL_TILED_PREPROCESS,
    "host_sbs_near_identical_resolve": HOST_SBS_NEAR_IDENTICAL_RESOLVE,
    "host_sbs_near_identical_finalize": HOST_SBS_NEAR_IDENTICAL_FINALIZE,
    "host_sbs_near_identical_reuse_depth": HOST_SBS_NEAR_IDENTICAL_REUSE_DEPTH,
    "host_sbs_gpu_trace": HOST_SBS_GPU_TRACE,
    "parallax_v2_live_renderer": PARALLAX_V2_LIVE_RENDERER,
    "parallax_v2_p010_y_renderer": PARALLAX_V2_P010_Y_RENDERER,
    "parallax_v2_live_mapping": PARALLAX_V2_LIVE_MAPPING,
    "parallax_v2_live_mask": PARALLAX_V2_LIVE_MASK,
    "sbs_reprojection_vertex": SBS_REPROJECTION_VERTEX,
    "sbs_flat_identity": SBS_FLAT_IDENTITY,
    "host_sbs_group_seed": HOST_SBS_GROUP_SEED,
    "host_sbs_group_seed_large": HOST_SBS_GROUP_SEED_LARGE,
    "host_sbs_group_link": HOST_SBS_GROUP_LINK,
    "host_sbs_group_flatten": HOST_SBS_GROUP_FLATTEN,
    "host_sbs_group_filter": HOST_SBS_GROUP_FILTER,
    "host_sbs_group_draw_seed": HOST_SBS_GROUP_DRAW_SEED,
    "host_sbs_group_draw_seed_large": HOST_SBS_GROUP_DRAW_SEED_LARGE,
    "host_sbs_group_draw_flatten": HOST_SBS_GROUP_DRAW_FLATTEN,
    "host_sbs_group_draw_filter": HOST_SBS_GROUP_DRAW_FILTER,
    "host_sbs_group_rows": HOST_SBS_GROUP_ROWS,
    "host_sbs_group_collect": HOST_SBS_GROUP_COLLECT,
    "host_sbs_group_histogram": HOST_SBS_GROUP_HISTOGRAM,
    "host_sbs_group_quantiles": HOST_SBS_GROUP_QUANTILES,
    "host_sbs_group_field": HOST_SBS_GROUP_FIELD,
    "host_sbs_text_given_mask_observe": HOST_SBS_TEXT_GIVEN_MASK_OBSERVE,
    "host_sbs_text_given_mask_judge": HOST_SBS_TEXT_GIVEN_MASK_JUDGE,
    "host_sbs_text_given_mask_matte": HOST_SBS_TEXT_GIVEN_MASK_MATTE,
}

PREPROCESS_GROUP = ClosureGroup(
    name="preprocess",
    description=(
        "Model-calibration identity closure; production compiles the fused root from the full producer closure."
    ),
    specs=(
        HOST_SBS_NEAR_IDENTICAL_FUSED_PREPROCESS,
        HOST_SBS_NEAR_IDENTICAL_TILED_PREPROCESS,
    ),
    root="",
    pinned_source_closure_sha256="e3c2d621aa2d66c6a663680d4b348b69647c0598b0ce77083eecda6f4340bfe3",
)

PARALLAX_V2_PRODUCER_GROUP = ClosureGroup(
    name="parallax_v2_producer",
    description=(
        "Complete authenticated producer: the depth model's input and the text mask network's, the final coordinate, and the completed text mask and identity."
    ),
    specs=(
        HOST_SBS_NEAR_IDENTICAL_FUSED_PREPROCESS,
        HOST_SBS_NEAR_IDENTICAL_TILED_PREPROCESS,
        BUFFER_TO_TEX,
        BUFFER_TO_TEX_PAD,
        DEPTH_COORDINATE_V2_MOMENTS,
        DEPTH_COORDINATE_V2_FRAME_RESOLVE,
        DEPTH_COORDINATE_V2_HISTOGRAM,
        DEPTH_COORDINATE_V2_PUBLISH,
        DEPTH_COORDINATE_V2_PAD,
        DEPTH_COORDINATE_V2_MAP,
        DEPTH_COORDINATE_V2_MAP_COMPACT,
        DEPTH_COORDINATE_V2_RELIEF,
        DEPTH_COORDINATE_V2_VERTICAL_LIMIT,
        DEPTH_COORDINATE_V2_LIMIT,
        DEPTH_COORDINATE_V2_VERTICAL_LIMIT_COMPACT,
        DEPTH_COORDINATE_V2_LIMIT_COMPACT,
        HOST_SBS_TEXT_MASK_PREPROCESS,
        HOST_SBS_TEXT_IDENTITY,
        HOST_SBS_TEXT_MASK_RESOLVE,
    ),
    root="",
    pinned_source_closure_sha256="924a2026fdae912cd6733f629bf790145e6c7a029758e3e2913b87ecc02b9bd2",
)

PARALLAX_V2_REPLAY_RESOLVE_GROUP = ClosureGroup(
    name="parallax_v2_replay_resolve",
    description=(
        "Raw-coordinate replay quantiles and camera resolve with synthetic depth health."
    ),
    specs=(
        DEPTH_COORDINATE_V2_QUANTILES,
        DEPTH_COORDINATE_V2_STATE_RESOLVE,
    ),
    root="",
    pinned_source_closure_sha256=None,
)

PARALLAX_V2_COORDINATE_DIAGNOSTIC_GROUP = ClosureGroup(
    name="parallax_v2_coordinate_diagnostic",
    description=(
        "Dump-only canonical-coordinate producer entry point."
    ),
    specs=(
        DEPTH_COORDINATE_V2_COORDINATE_DIAGNOSTIC,
    ),
    root="",
    pinned_source_closure_sha256=None,
)

NEAR_IDENTICAL_DETECTOR_GROUP = ClosureGroup(
    name="near_identical_detector",
    description=(
        "Mandatory GPU reuse arbitration, finalization, and reuse-depth closure."
    ),
    specs=(
        HOST_SBS_NEAR_IDENTICAL_RESOLVE,
        HOST_SBS_NEAR_IDENTICAL_FINALIZE,
        HOST_SBS_NEAR_IDENTICAL_REUSE_DEPTH,
    ),
    root="",
    pinned_source_closure_sha256=None,
)

GPU_TRACE_GROUP = ClosureGroup(
    name="gpu_trace",
    description=(
        "Optional diagnostic GPU completion trace."
    ),
    specs=(
        HOST_SBS_GPU_TRACE,
    ),
    root="",
    pinned_source_closure_sha256=None,
)

PARALLAX_V2_LIVE_RENDERER_GROUP = ClosureGroup(
    name="parallax_v2_live_renderer",
    description=(
        "Authenticated live signed-parallax renderer and shared fullscreen vertex shader."
    ),
    specs=(
        PARALLAX_V2_LIVE_RENDERER,
        SBS_REPROJECTION_VERTEX,
    ),
    root="",
    pinned_source_closure_sha256="2540435a165bf464d4a97359f0b0a2e688fbbb44a9f79578bce20fce37571301",
)

PARALLAX_V2_P010_Y_GROUP = ClosureGroup(
    name="parallax_v2_p010_y",
    description=(
        "Optional fail-open P010 luma MRT renderer."
    ),
    specs=(
        PARALLAX_V2_P010_Y_RENDERER,
    ),
    root="",
    pinned_source_closure_sha256=None,
)

SBS_FLAT_FALLBACK_GROUP = ClosureGroup(
    name="sbs_flat_fallback",
    description=(
        "Independent authenticated flat-identity fallback and shared fullscreen vertex shader."
    ),
    specs=(
        SBS_FLAT_IDENTITY,
        SBS_REPROJECTION_VERTEX,
    ),
    root="",
    pinned_source_closure_sha256=None,
)

PARALLAX_V2_LIVE_DIAGNOSTIC_GROUP = ClosureGroup(
    name="parallax_v2_live_diagnostic",
    description=(
        "Dump-only live inverse-map and mask renderers."
    ),
    specs=(
        PARALLAX_V2_LIVE_MAPPING,
        PARALLAX_V2_LIVE_MASK,
    ),
    root="",
    pinned_source_closure_sha256=None,
)

TEXT_GROUP_PLANES_GROUP = ClosureGroup(
    name="text_group_planes",
    description=(
        "Spatial text groups, signed depth quantiles and the conditioned per-eye scene field."
    ),
    specs=(
        HOST_SBS_GROUP_SEED,
        HOST_SBS_GROUP_SEED_LARGE,
        HOST_SBS_GROUP_LINK,
        HOST_SBS_GROUP_FLATTEN,
        HOST_SBS_GROUP_FILTER,
        HOST_SBS_GROUP_DRAW_SEED,
        HOST_SBS_GROUP_DRAW_SEED_LARGE,
        HOST_SBS_GROUP_DRAW_FLATTEN,
        HOST_SBS_GROUP_DRAW_FILTER,
        HOST_SBS_GROUP_ROWS,
        HOST_SBS_GROUP_COLLECT,
        HOST_SBS_GROUP_HISTOGRAM,
        HOST_SBS_GROUP_QUANTILES,
        HOST_SBS_GROUP_FIELD,
    ),
    root="",
    pinned_source_closure_sha256=None,
)

TEXT_GIVEN_MASK_GROUP = ClosureGroup(
    name="text_given_mask",
    description=(
        "A mask the host is given (a Game 3D text game's helper): its matte for the shared text chain."
    ),
    specs=(
        HOST_SBS_TEXT_GIVEN_MASK_OBSERVE,
        HOST_SBS_TEXT_GIVEN_MASK_JUDGE,
        HOST_SBS_TEXT_GIVEN_MASK_MATTE,
    ),
    root="",
    pinned_source_closure_sha256=None,
)

CLOSURE_GROUPS: Dict[str, ClosureGroup] = {
    "preprocess": PREPROCESS_GROUP,
    "parallax_v2_producer": PARALLAX_V2_PRODUCER_GROUP,
    "parallax_v2_replay_resolve": PARALLAX_V2_REPLAY_RESOLVE_GROUP,
    "parallax_v2_coordinate_diagnostic": PARALLAX_V2_COORDINATE_DIAGNOSTIC_GROUP,
    "near_identical_detector": NEAR_IDENTICAL_DETECTOR_GROUP,
    "gpu_trace": GPU_TRACE_GROUP,
    "parallax_v2_live_renderer": PARALLAX_V2_LIVE_RENDERER_GROUP,
    "parallax_v2_p010_y": PARALLAX_V2_P010_Y_GROUP,
    "sbs_flat_fallback": SBS_FLAT_FALLBACK_GROUP,
    "parallax_v2_live_diagnostic": PARALLAX_V2_LIVE_DIAGNOSTIC_GROUP,
    "text_group_planes": TEXT_GROUP_PLANES_GROUP,
    "text_given_mask": TEXT_GIVEN_MASK_GROUP,
}
