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


DEPTH_FIELD_CUT_PICTURE = ShaderSpec(
    source_file="depth_field_cut_cs.hlsl",
    source_entrypoint="picture_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_CUT_MATCH = ShaderSpec(
    source_file="depth_field_cut_cs.hlsl",
    source_entrypoint="match_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_CUT_DECIDE = ShaderSpec(
    source_file="depth_field_cut_cs.hlsl",
    source_entrypoint="decide_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_RANGE_PICTURE = ShaderSpec(
    source_file="depth_field_range_cs.hlsl",
    source_entrypoint="picture_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_RANGE_STRUCTURE = ShaderSpec(
    source_file="depth_field_range_cs.hlsl",
    source_entrypoint="structure_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_RANGE_CHANGE = ShaderSpec(
    source_file="depth_field_range_cs.hlsl",
    source_entrypoint="change_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_RANGE_CALM = ShaderSpec(
    source_file="depth_field_range_cs.hlsl",
    source_entrypoint="calm_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_RANGE_TAILS = ShaderSpec(
    source_file="depth_field_range_cs.hlsl",
    source_entrypoint="tails_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_RANGE_STATE = ShaderSpec(
    source_file="depth_field_range_cs.hlsl",
    source_entrypoint="state_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_SLOPES = ShaderSpec(
    source_file="depth_field_shape_cs.hlsl",
    source_entrypoint="slopes_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_BLUR = ShaderSpec(
    source_file="depth_field_shape_cs.hlsl",
    source_entrypoint="blur_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_RIMS = ShaderSpec(
    source_file="depth_field_shape_cs.hlsl",
    source_entrypoint="rims_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_SPREAD = ShaderSpec(
    source_file="depth_field_shape_cs.hlsl",
    source_entrypoint="spread_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_WISH = ShaderSpec(
    source_file="depth_field_shape_cs.hlsl",
    source_entrypoint="wish_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_DEPTH = ShaderSpec(
    source_file="depth_field_shape_cs.hlsl",
    source_entrypoint="depth_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_RELAX = ShaderSpec(
    source_file="depth_field_shape_solve_cs.hlsl",
    source_entrypoint="relax_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_RESIDUAL = ShaderSpec(
    source_file="depth_field_shape_solve_cs.hlsl",
    source_entrypoint="residual_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_RESTRICT = ShaderSpec(
    source_file="depth_field_shape_solve_cs.hlsl",
    source_entrypoint="restrict_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_RESTRICT_WISH = ShaderSpec(
    source_file="depth_field_shape_solve_cs.hlsl",
    source_entrypoint="restrict_wish_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_COARSEN = ShaderSpec(
    source_file="depth_field_shape_solve_cs.hlsl",
    source_entrypoint="coarsen_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_SMALL = ShaderSpec(
    source_file="depth_field_shape_solve_cs.hlsl",
    source_entrypoint="small_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_SHAPE_PAIR = ShaderSpec(
    source_file="depth_field_shape_solve_cs.hlsl",
    source_entrypoint="pair_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_LIMIT = ShaderSpec(
    source_file="depth_field_limit_cs.hlsl",
    source_entrypoint="main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_GAPS = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="gaps_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_SIDES = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="sides_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_EQUATION = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="equation_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_COARSER = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="coarser_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_SYSTEM = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="system_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_ADD = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="add_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_RELAX = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="relax_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_REST = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="rest_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_SMALL = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="small_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_PAIR = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="pair_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_WIDE = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="wide_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_STEADY = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="steady_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_FINISH = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="finish_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PULL_SWEEP = ShaderSpec(
    source_file="depth_field_pull_cs.hlsl",
    source_entrypoint="sweep_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_POOL = ShaderSpec(
    source_file="depth_field_height_cs.hlsl",
    source_entrypoint="pool_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_LINKS = ShaderSpec(
    source_file="depth_field_height_cs.hlsl",
    source_entrypoint="links_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_ROWS = ShaderSpec(
    source_file="depth_field_height_cs.hlsl",
    source_entrypoint="rows_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_RELAX = ShaderSpec(
    source_file="depth_field_height_solve_cs.hlsl",
    source_entrypoint="relax_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_RESIDUAL = ShaderSpec(
    source_file="depth_field_height_solve_cs.hlsl",
    source_entrypoint="residual_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_RESTRICT = ShaderSpec(
    source_file="depth_field_height_solve_cs.hlsl",
    source_entrypoint="restrict_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_RESTRICT_WISH = ShaderSpec(
    source_file="depth_field_height_solve_cs.hlsl",
    source_entrypoint="restrict_wish_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_COARSEN = ShaderSpec(
    source_file="depth_field_height_solve_cs.hlsl",
    source_entrypoint="coarsen_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_INVERSE = ShaderSpec(
    source_file="depth_field_height_solve_cs.hlsl",
    source_entrypoint="inverse_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_SMALL = ShaderSpec(
    source_file="depth_field_height_solve_cs.hlsl",
    source_entrypoint="small_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HEIGHT_PAIR = ShaderSpec(
    source_file="depth_field_height_solve_cs.hlsl",
    source_entrypoint="pair_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_EYES = ShaderSpec(
    source_file="depth_field_eyes_cs.hlsl",
    source_entrypoint="main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PLAN_DISPATCH = ShaderSpec(
    source_file="depth_field_plan_cs.hlsl",
    source_entrypoint="dispatch_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_PLAN_DONE = ShaderSpec(
    source_file="depth_field_plan_cs.hlsl",
    source_entrypoint="done_main",
    source_target="cs_5_0",
)
DEPTH_FIELD_HISTORY = ShaderSpec(
    source_file="depth_field_history_cs.hlsl",
    source_entrypoint="main",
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
HOST_SBS_LETTERS_BEGIN = ShaderSpec(
    source_file="host_sbs_letters_memory_cs.hlsl",
    source_entrypoint="begin_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_ROWS = ShaderSpec(
    source_file="host_sbs_text_groups_cs.hlsl",
    source_entrypoint="rows_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_ROWS_UNCHECKED = ShaderSpec(
    source_file="host_sbs_text_groups_cs.hlsl",
    source_entrypoint="rows_unchecked_main",
    source_target="cs_5_0",
)
HOST_SBS_GROUP_SEED = ShaderSpec(
    source_file="host_sbs_text_groups_cs.hlsl",
    source_entrypoint="seed_main",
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
HOST_SBS_GROUP_ORDER = ShaderSpec(
    source_file="host_sbs_group_planes_cs.hlsl",
    source_entrypoint="order_main",
    source_target="cs_5_0",
)
HOST_SBS_LETTERS_LIST = ShaderSpec(
    source_file="host_sbs_letters_cs.hlsl",
    source_entrypoint="list_main",
    source_target="cs_5_0",
)
HOST_SBS_LETTERS_COMPARE = ShaderSpec(
    source_file="host_sbs_letters_memory_cs.hlsl",
    source_entrypoint="compare_main",
    source_target="cs_5_0",
)
HOST_SBS_LETTERS_DECIDE = ShaderSpec(
    source_file="host_sbs_letters_memory_cs.hlsl",
    source_entrypoint="decide_main",
    source_target="cs_5_0",
)
HOST_SBS_LETTERS_SETTLE = ShaderSpec(
    source_file="host_sbs_letters_memory_cs.hlsl",
    source_entrypoint="settle_main",
    source_target="cs_5_0",
)
HOST_SBS_LETTERS_REMEMBER = ShaderSpec(
    source_file="host_sbs_letters_memory_cs.hlsl",
    source_entrypoint="remember_main",
    source_target="cs_5_0",
)
HOST_SBS_LETTERS_WIPE = ShaderSpec(
    source_file="host_sbs_letters_cs.hlsl",
    source_entrypoint="wipe_main",
    source_target="cs_5_0",
)
HOST_SBS_LETTERS_EDGE = ShaderSpec(
    source_file="host_sbs_letters_cs.hlsl",
    source_entrypoint="edge_main",
    source_target="cs_5_0",
)
HOST_SBS_LETTERS_FILL = ShaderSpec(
    source_file="host_sbs_letters_cs.hlsl",
    source_entrypoint="fill_main",
    source_target="cs_5_0",
)
HOST_SBS_LETTERS_FILL_LINEAR = ShaderSpec(
    source_file="host_sbs_letters_cs.hlsl",
    source_entrypoint="fill_linear_main",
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
    "depth_field_cut_picture": DEPTH_FIELD_CUT_PICTURE,
    "depth_field_cut_match": DEPTH_FIELD_CUT_MATCH,
    "depth_field_cut_decide": DEPTH_FIELD_CUT_DECIDE,
    "depth_field_range_picture": DEPTH_FIELD_RANGE_PICTURE,
    "depth_field_range_structure": DEPTH_FIELD_RANGE_STRUCTURE,
    "depth_field_range_change": DEPTH_FIELD_RANGE_CHANGE,
    "depth_field_range_calm": DEPTH_FIELD_RANGE_CALM,
    "depth_field_range_tails": DEPTH_FIELD_RANGE_TAILS,
    "depth_field_range_state": DEPTH_FIELD_RANGE_STATE,
    "depth_field_shape_slopes": DEPTH_FIELD_SHAPE_SLOPES,
    "depth_field_shape_blur": DEPTH_FIELD_SHAPE_BLUR,
    "depth_field_shape_rims": DEPTH_FIELD_SHAPE_RIMS,
    "depth_field_shape_spread": DEPTH_FIELD_SHAPE_SPREAD,
    "depth_field_shape_wish": DEPTH_FIELD_SHAPE_WISH,
    "depth_field_shape_depth": DEPTH_FIELD_SHAPE_DEPTH,
    "depth_field_shape_relax": DEPTH_FIELD_SHAPE_RELAX,
    "depth_field_shape_residual": DEPTH_FIELD_SHAPE_RESIDUAL,
    "depth_field_shape_restrict": DEPTH_FIELD_SHAPE_RESTRICT,
    "depth_field_shape_restrict_wish": DEPTH_FIELD_SHAPE_RESTRICT_WISH,
    "depth_field_shape_coarsen": DEPTH_FIELD_SHAPE_COARSEN,
    "depth_field_shape_small": DEPTH_FIELD_SHAPE_SMALL,
    "depth_field_shape_pair": DEPTH_FIELD_SHAPE_PAIR,
    "depth_field_limit": DEPTH_FIELD_LIMIT,
    "depth_field_pull_gaps": DEPTH_FIELD_PULL_GAPS,
    "depth_field_pull_sides": DEPTH_FIELD_PULL_SIDES,
    "depth_field_pull_equation": DEPTH_FIELD_PULL_EQUATION,
    "depth_field_pull_coarser": DEPTH_FIELD_PULL_COARSER,
    "depth_field_pull_system": DEPTH_FIELD_PULL_SYSTEM,
    "depth_field_pull_add": DEPTH_FIELD_PULL_ADD,
    "depth_field_pull_relax": DEPTH_FIELD_PULL_RELAX,
    "depth_field_pull_rest": DEPTH_FIELD_PULL_REST,
    "depth_field_pull_small": DEPTH_FIELD_PULL_SMALL,
    "depth_field_pull_pair": DEPTH_FIELD_PULL_PAIR,
    "depth_field_pull_wide": DEPTH_FIELD_PULL_WIDE,
    "depth_field_pull_steady": DEPTH_FIELD_PULL_STEADY,
    "depth_field_pull_finish": DEPTH_FIELD_PULL_FINISH,
    "depth_field_pull_sweep": DEPTH_FIELD_PULL_SWEEP,
    "depth_field_height_pool": DEPTH_FIELD_HEIGHT_POOL,
    "depth_field_height_links": DEPTH_FIELD_HEIGHT_LINKS,
    "depth_field_height_rows": DEPTH_FIELD_HEIGHT_ROWS,
    "depth_field_height_relax": DEPTH_FIELD_HEIGHT_RELAX,
    "depth_field_height_residual": DEPTH_FIELD_HEIGHT_RESIDUAL,
    "depth_field_height_restrict": DEPTH_FIELD_HEIGHT_RESTRICT,
    "depth_field_height_restrict_wish": DEPTH_FIELD_HEIGHT_RESTRICT_WISH,
    "depth_field_height_coarsen": DEPTH_FIELD_HEIGHT_COARSEN,
    "depth_field_height_inverse": DEPTH_FIELD_HEIGHT_INVERSE,
    "depth_field_height_small": DEPTH_FIELD_HEIGHT_SMALL,
    "depth_field_height_pair": DEPTH_FIELD_HEIGHT_PAIR,
    "depth_field_eyes": DEPTH_FIELD_EYES,
    "depth_field_plan_dispatch": DEPTH_FIELD_PLAN_DISPATCH,
    "depth_field_plan_done": DEPTH_FIELD_PLAN_DONE,
    "depth_field_history": DEPTH_FIELD_HISTORY,
    "host_sbs_text_mask_preprocess": HOST_SBS_TEXT_MASK_PREPROCESS,
    "host_sbs_text_identity": HOST_SBS_TEXT_IDENTITY,
    "host_sbs_text_mask_resolve": HOST_SBS_TEXT_MASK_RESOLVE,
    "host_sbs_near_identical_fused_preprocess": HOST_SBS_NEAR_IDENTICAL_FUSED_PREPROCESS,
    "host_sbs_near_identical_tiled_preprocess": HOST_SBS_NEAR_IDENTICAL_TILED_PREPROCESS,
    "host_sbs_near_identical_resolve": HOST_SBS_NEAR_IDENTICAL_RESOLVE,
    "host_sbs_near_identical_finalize": HOST_SBS_NEAR_IDENTICAL_FINALIZE,
    "host_sbs_gpu_trace": HOST_SBS_GPU_TRACE,
    "parallax_v2_live_renderer": PARALLAX_V2_LIVE_RENDERER,
    "parallax_v2_p010_y_renderer": PARALLAX_V2_P010_Y_RENDERER,
    "parallax_v2_live_mapping": PARALLAX_V2_LIVE_MAPPING,
    "parallax_v2_live_mask": PARALLAX_V2_LIVE_MASK,
    "sbs_reprojection_vertex": SBS_REPROJECTION_VERTEX,
    "sbs_flat_identity": SBS_FLAT_IDENTITY,
    "host_sbs_letters_begin": HOST_SBS_LETTERS_BEGIN,
    "host_sbs_group_rows": HOST_SBS_GROUP_ROWS,
    "host_sbs_group_rows_unchecked": HOST_SBS_GROUP_ROWS_UNCHECKED,
    "host_sbs_group_seed": HOST_SBS_GROUP_SEED,
    "host_sbs_group_link": HOST_SBS_GROUP_LINK,
    "host_sbs_group_flatten": HOST_SBS_GROUP_FLATTEN,
    "host_sbs_group_filter": HOST_SBS_GROUP_FILTER,
    "host_sbs_group_collect": HOST_SBS_GROUP_COLLECT,
    "host_sbs_group_histogram": HOST_SBS_GROUP_HISTOGRAM,
    "host_sbs_group_quantiles": HOST_SBS_GROUP_QUANTILES,
    "host_sbs_group_order": HOST_SBS_GROUP_ORDER,
    "host_sbs_letters_list": HOST_SBS_LETTERS_LIST,
    "host_sbs_letters_compare": HOST_SBS_LETTERS_COMPARE,
    "host_sbs_letters_decide": HOST_SBS_LETTERS_DECIDE,
    "host_sbs_letters_settle": HOST_SBS_LETTERS_SETTLE,
    "host_sbs_letters_remember": HOST_SBS_LETTERS_REMEMBER,
    "host_sbs_letters_wipe": HOST_SBS_LETTERS_WIPE,
    "host_sbs_letters_edge": HOST_SBS_LETTERS_EDGE,
    "host_sbs_letters_fill": HOST_SBS_LETTERS_FILL,
    "host_sbs_letters_fill_linear": HOST_SBS_LETTERS_FILL_LINEAR,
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
    pinned_source_closure_sha256="4a6027c1e6bca33cbe215b0f3ccc3858b5b226293a744cf96b971c85d9903427",
)

PARALLAX_V2_PRODUCER_GROUP = ClosureGroup(
    name="parallax_v2_producer",
    description=(
        "The producer: the depth network's input, the depth field's passes, the text mask with its input and identity."
    ),
    specs=(
        HOST_SBS_NEAR_IDENTICAL_FUSED_PREPROCESS,
        HOST_SBS_NEAR_IDENTICAL_TILED_PREPROCESS,
        DEPTH_FIELD_CUT_PICTURE,
        DEPTH_FIELD_CUT_MATCH,
        DEPTH_FIELD_CUT_DECIDE,
        DEPTH_FIELD_RANGE_PICTURE,
        DEPTH_FIELD_RANGE_STRUCTURE,
        DEPTH_FIELD_RANGE_CHANGE,
        DEPTH_FIELD_RANGE_CALM,
        DEPTH_FIELD_RANGE_TAILS,
        DEPTH_FIELD_RANGE_STATE,
        DEPTH_FIELD_SHAPE_SLOPES,
        DEPTH_FIELD_SHAPE_BLUR,
        DEPTH_FIELD_SHAPE_RIMS,
        DEPTH_FIELD_SHAPE_SPREAD,
        DEPTH_FIELD_SHAPE_WISH,
        DEPTH_FIELD_SHAPE_DEPTH,
        DEPTH_FIELD_SHAPE_RELAX,
        DEPTH_FIELD_SHAPE_RESIDUAL,
        DEPTH_FIELD_SHAPE_RESTRICT,
        DEPTH_FIELD_SHAPE_RESTRICT_WISH,
        DEPTH_FIELD_SHAPE_COARSEN,
        DEPTH_FIELD_SHAPE_SMALL,
        DEPTH_FIELD_SHAPE_PAIR,
        DEPTH_FIELD_LIMIT,
        DEPTH_FIELD_PULL_GAPS,
        DEPTH_FIELD_PULL_SIDES,
        DEPTH_FIELD_PULL_EQUATION,
        DEPTH_FIELD_PULL_COARSER,
        DEPTH_FIELD_PULL_SYSTEM,
        DEPTH_FIELD_PULL_ADD,
        DEPTH_FIELD_PULL_RELAX,
        DEPTH_FIELD_PULL_REST,
        DEPTH_FIELD_PULL_SMALL,
        DEPTH_FIELD_PULL_PAIR,
        DEPTH_FIELD_PULL_WIDE,
        DEPTH_FIELD_PULL_STEADY,
        DEPTH_FIELD_PULL_FINISH,
        DEPTH_FIELD_PULL_SWEEP,
        DEPTH_FIELD_HEIGHT_POOL,
        DEPTH_FIELD_HEIGHT_LINKS,
        DEPTH_FIELD_HEIGHT_ROWS,
        DEPTH_FIELD_HEIGHT_RELAX,
        DEPTH_FIELD_HEIGHT_RESIDUAL,
        DEPTH_FIELD_HEIGHT_RESTRICT,
        DEPTH_FIELD_HEIGHT_RESTRICT_WISH,
        DEPTH_FIELD_HEIGHT_COARSEN,
        DEPTH_FIELD_HEIGHT_INVERSE,
        DEPTH_FIELD_HEIGHT_SMALL,
        DEPTH_FIELD_HEIGHT_PAIR,
        DEPTH_FIELD_EYES,
        DEPTH_FIELD_PLAN_DISPATCH,
        DEPTH_FIELD_PLAN_DONE,
        DEPTH_FIELD_HISTORY,
        HOST_SBS_TEXT_MASK_PREPROCESS,
        HOST_SBS_TEXT_IDENTITY,
        HOST_SBS_TEXT_MASK_RESOLVE,
    ),
    root="",
    pinned_source_closure_sha256="70b6b67a9075100b8b5d9817cb59a42a46d52c90dc579bbbf9174970e897227f",
)

NEAR_IDENTICAL_DETECTOR_GROUP = ClosureGroup(
    name="near_identical_detector",
    description=(
        "Whether a picture keeps the last depth, decided on the card."
    ),
    specs=(
        HOST_SBS_NEAR_IDENTICAL_RESOLVE,
        HOST_SBS_NEAR_IDENTICAL_FINALIZE,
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
    pinned_source_closure_sha256="84b758eb2a0e4b6cb85d51f3044b45d703149018b1707b61bf7d2fa340dc4f21",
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
        "The letters of subtitles, titles and logos: which belong together, how deep each text stands, and what the draw shows of it."
    ),
    specs=(
        HOST_SBS_LETTERS_BEGIN,
        HOST_SBS_GROUP_ROWS,
        HOST_SBS_GROUP_ROWS_UNCHECKED,
        HOST_SBS_GROUP_SEED,
        HOST_SBS_GROUP_LINK,
        HOST_SBS_GROUP_FLATTEN,
        HOST_SBS_GROUP_FILTER,
        HOST_SBS_GROUP_COLLECT,
        HOST_SBS_GROUP_HISTOGRAM,
        HOST_SBS_GROUP_QUANTILES,
        HOST_SBS_GROUP_ORDER,
        HOST_SBS_LETTERS_LIST,
        HOST_SBS_LETTERS_COMPARE,
        HOST_SBS_LETTERS_DECIDE,
        HOST_SBS_LETTERS_SETTLE,
        HOST_SBS_LETTERS_REMEMBER,
        HOST_SBS_LETTERS_WIPE,
        HOST_SBS_LETTERS_EDGE,
        HOST_SBS_LETTERS_FILL,
        HOST_SBS_LETTERS_FILL_LINEAR,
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
    "near_identical_detector": NEAR_IDENTICAL_DETECTOR_GROUP,
    "gpu_trace": GPU_TRACE_GROUP,
    "parallax_v2_live_renderer": PARALLAX_V2_LIVE_RENDERER_GROUP,
    "parallax_v2_p010_y": PARALLAX_V2_P010_Y_GROUP,
    "sbs_flat_fallback": SBS_FLAT_FALLBACK_GROUP,
    "parallax_v2_live_diagnostic": PARALLAX_V2_LIVE_DIAGNOSTIC_GROUP,
    "text_group_planes": TEXT_GROUP_PLANES_GROUP,
    "text_given_mask": TEXT_GIVEN_MASK_GROUP,
}
