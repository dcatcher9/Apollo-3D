"""Schema versions, fixed vocabularies and the canonical JSON digest of an evaluation run."""

from __future__ import annotations

import hashlib
import json
from typing import Any

import whole_clip_raw_contract
import prod_zipdepth_convex2x as prod_convex2x

EVAL_SCHEMA = whole_clip_raw_contract.EVALUATOR_SCHEMA  # harness 22 or direct 25
PARALLAX_V2_LIVE_RENDERER = "depth-coordinate-v2-live-signed-parallax"
BASELINE_SNAPSHOT_SCHEMA = 1
BASELINE_SNAPSHOT_FILE = "baseline_snapshot.json"
_COMPOSITE_DEPTH_CONTRACT = prod_convex2x.load_contract()
COMPOSITE_DEPTH_MODEL = str(
    _COMPOSITE_DEPTH_CONTRACT["sources"]["fused_onnx"]["logical_model"])
COMPOSITE_DEPTH_RUNTIME = "dav2_zipdepth_convex2x_composite"
COMPOSITE_DEPTH_ENGINE_RECIPE = str(
    _COMPOSITE_DEPTH_CONTRACT["tensorrt"]["engine_recipe"]
)
RETIRED_BASELINE_META_KEYS = frozenset({
    "profile", "literal_bestv2", "adaptive_pop", "adaptive_pop_max", "zero_plane",
})
TRAINING_LABEL_STATUS = "qualified"
TRAINING_LABEL_ROLES = {"reward", "risk", "hard"}
CONTENT_TYPES = {
    "ai-generated",
    "anime",
    "unclassified",
    "synthetic",
    "real-capture",
    "animation",
    "simulation",
}


def sha256_json(value: Any) -> str:
    return hashlib.sha256(json.dumps(
        value, sort_keys=True, separators=(",", ":")).encode("utf-8")).hexdigest()[:16]
