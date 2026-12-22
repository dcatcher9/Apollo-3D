"""Preview arbitrary near objects or RVM portraits over new scenes using native SBS eye maps."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil

import run_eval
import whole_clip_raw_contract as raw_contract
import numpy as np
from PIL import Image, ImageOps

from eval_support import require_distinct_results
from foreground_warp import candidate_files, candidate_shift, project_strips, source_shift
from sbsbench import prepared_content_rect
from sbsbench_image_ops import _sample_rgb_uv, _sample_scalar_uv
from sbsbench_io import indexed_files, load_depth, load_rgb, load_warp_mapping


# PeterL1n/RobustVideoMatting v1.0.0, rvm_mobilenetv3_fp32.onnx
MODEL_SHA256 = "88d4531297118f595bf2fd60f6f566aec2e559393802d1f436c380f0cbbd2828"


class PersonMatte:
    """One recurrent sequence per shot. Both eyes see the same foreground estimate."""

    def __init__(self, model, ratio):
        import onnxruntime as ort

        data = model.read_bytes()
        if hashlib.sha256(data).hexdigest() != MODEL_SHA256:
            raise ValueError("Expected the v1.0.0 RVM MobileNetV3 FP32 ONNX file")
        self.session = ort.InferenceSession(data, providers=["CPUExecutionProvider"])
        self.ratio = np.array([ratio], dtype=np.float32)
        self.states = [np.zeros((1, 1, 1, 1), np.float32) for _ in range(4)]

    def __call__(self, source):
        inputs = {f"r{i}i": value for i, value in enumerate(self.states, 1)}
        inputs["src"] = np.ascontiguousarray(source.transpose(2, 0, 1)[None])
        inputs["downsample_ratio"] = self.ratio
        color, alpha, *self.states = self.session.run(
            ["fgr", "pha", "r1o", "r2o", "r3o", "r4o"], inputs)
        if not np.isfinite(color).all() or not np.isfinite(alpha).all():
            raise ValueError("Non-finite RVM result")
        return color[0].transpose(1, 2, 0).clip(0, 1), alpha[0, 0].clip(0, 1)


def background_pair(image, size, disparity):
    """Crop a larger plate so a feature lands disparity pixels farther right in the right eye."""
    width, height = size
    if not 0 <= disparity < width:
        raise ValueError("Background disparity must be in [0, eye width)")
    plate = ImageOps.fit(ImageOps.exif_transpose(image).convert("RGB"), (width + disparity, height),
                         method=Image.Resampling.LANCZOS)
    pixels = np.asarray(plate, dtype=np.float32) / 255
    return np.concatenate((pixels[:, disparity:], pixels[:, :width]), axis=1)


def project_person(color, alpha, source_u):
    """Use exact GPU-selected coordinates. Filter premultiplied SDR color and coverage together."""
    height, width = alpha.shape
    if color.shape != (height, width, 3) or source_u.shape != (height, 2 * width):
        raise ValueError("Expected full-resolution, matched SBS maps and foreground")
    v = (np.arange(height, dtype=np.float32)[:, None] + 0.5) / height
    # Outside the camera image reveal the plate, never stretch a clipped person to the border.
    valid = (source_u >= 0) & (source_u <= 1)
    u = np.clip(source_u, 0, 1)
    coverage = _sample_scalar_uv(alpha, u, v) * valid
    rgb = _sample_rgb_uv(color * alpha[..., None], u, v) * valid[..., None]
    return rgb, coverage[..., None]


def connected_foreground(depth, seed_depth):
    """Grow near seeds along continuous surfaces, stopping at depth cliffs."""
    from scipy.ndimage import label, minimum_filter

    # A close subject can occupy over half a row. Use the farther quartile
    # to avoid mistaking the middle of a wide torso for the floor.
    relative = depth - np.quantile(depth, 0.25, axis=1, keepdims=True).astype(np.float32)
    eligible = (relative > 0.03) & (depth > seed_depth * 0.5)
    # A spike at a cliff must not authorize the entire adjacent surface.
    seeds = minimum_filter((relative >= 0.09) & (depth >= seed_depth), size=5)
    if not seeds.any():
        return np.zeros_like(depth)
    # Insert one cell between neighboring pixels so a jump blocks only
    # the crossing, without deleting either of its endpoints.
    h, w = depth.shape
    jump = 0.045
    graph = np.zeros((2 * h - 1, 2 * w - 1), dtype=bool)
    graph[::2, ::2] = eligible
    graph[::2, 1::2] = eligible[:, :-1] & eligible[:, 1:] & (np.abs(np.diff(depth, axis=1)) < jump)
    graph[1::2, ::2] = eligible[:-1] & eligible[1:] & (np.abs(np.diff(depth, axis=0)) < jump)
    components, count = label(graph)
    pixels = components[::2, ::2]
    keep = np.zeros(count + 1, dtype=bool)
    keep[pixels[seeds]] = True
    t = np.clip((relative - 0.03) / 0.06, 0, 1)
    return keep[pixels] * t * t * (3 - 2 * t)


def depth_matte(raw, size, rect, seed_depth):
    """One matte from the current fused model result, before parallax conditioning."""
    width, height = size
    left, top, right, bottom = rect
    u = (np.arange(left, right, dtype=np.float32) + 0.5) / width
    v = (np.arange(top, bottom, dtype=np.float32)[:, None] + 0.5) / height
    depth = _sample_scalar_uv(raw, u, v)
    low, high = np.percentile(depth, (1, 99))
    matte = np.zeros((height, width), np.float32)
    if high > low:
        normalized = (depth - np.float32(low)) / np.float32(high - low)
        matte[top:bottom, left:right] = connected_foreground(normalized, seed_depth)
    return matte


def as_png(values):
    return Image.fromarray(np.rint(values.clip(0, 1) * 255).astype(np.uint8))


def ambient_light(source, alpha, rect, previous=None):
    """One low-frequency SDR backdrop shared by both eyes. History holds light only."""
    from scipy.ndimage import gaussian_filter, maximum_filter

    left, top, right, bottom = rect
    picture = source[top:bottom, left:right]
    # Exclude partial coverage and a safety rim before reducing to a light grid.
    keep = maximum_filter(alpha[top:bottom, left:right], size=9) <= 0
    shape = (32, 18)
    if not keep.any():
        return np.zeros((shape[1], shape[0], 3), np.float32) if previous is None else previous
    # Resize color sums and weights separately to avoid dark silhouettes in the light.
    def reduce_grid(plane):
        return np.asarray(Image.fromarray(plane.astype(np.float32)).resize(shape, Image.Resampling.BOX))

    weights = reduce_grid(keep)
    sums = np.stack([reduce_grid(channel * keep) for channel in picture.transpose(2, 0, 1)], axis=2)
    weight = gaussian_filter(weights, 2.5)[..., None]
    light = gaussian_filter(sums, (2.5, 2.5, 0))
    # Use the visible background average where the subject fills the entire neighborhood.
    mean = picture[keep].mean(axis=0)
    light = (light + 0.02 * mean) / (weight + 0.02)
    if previous is not None and np.mean(np.abs(light - previous)) < 0.18:
        light = previous + 0.15 * (light - previous)
    return light


def depth_range(paths, shape):
    """One slider scale per shot. Never rescale individual frames to their extrema."""
    samples = [load_depth(path, shape)[::8, ::8].copy() for path in paths]
    low, high = np.percentile(samples, (1, 99))
    return float(low), float(high)


def project_depth(raw, source_u, low, high):
    """8-bit preview only. Zero means unavailable, 1..255 go from far to near."""
    height = source_u.shape[0]
    if high <= low or raw.max() == raw.min():
        return np.zeros(source_u.shape, np.uint8)
    v = (np.arange(height, dtype=np.float32)[:, None] + 0.5) / height
    depth = _sample_scalar_uv(raw, np.clip(source_u, 0, 1), v)
    codes = 1 + np.rint(254 * np.clip((depth - low) / (high - low), 0, 1))
    return np.where((source_u >= 0) & (source_u <= 1), codes, 0).astype(np.uint8)


def preview(clip_dir, model, background, output_root, disparity, ratio, seed_depth=None,
            forward=False, candidate=False, focus=False):
    run = clip_dir.parent
    clip = clip_dir.name
    results = json.loads((run / "results.json").read_text(encoding="utf-8"))
    metadata = results["meta"]
    if metadata["metric_runtime"] != run_eval.metric_runtime_provenance():
        raise ValueError("Use the same numeric runtime as the capture")
    root = Path(metadata["clips_root"])
    require_distinct_results(run, output_root)
    require_distinct_results(root, output_root)
    out = output_root / clip
    evidence = run_eval.authoritative_remeasurement_clip_meta(results, clip, root, run)
    if not evidence.get("parallax_v2_live"):
        raise ValueError("Requires an ordinary V2 estimator capture")
    shape = json.loads((clip_dir / "warp_map_shape.json").read_text(encoding="utf-8"))
    size = (shape["source_width"], shape["source_height"])
    rect = (0, 0, *size)
    if "preparation_geometry" in evidence:
        rect = prepared_content_rect(evidence["preparation_geometry"], size[::-1])
    if (size != (shape["eye_width"], shape["eye_height"]) or
            shape["content_scale_x"] != 1 or shape["content_scale_y"] != 1):
        raise ValueError("Only 1:1 full-frame SDR captures are supported")
    frames = indexed_files(str(root / clip / "frame_*.*"), "frame_")
    maps = indexed_files(str(clip_dir / "warp_map_*.f32"), "warp_map_")
    originals = indexed_files(str(clip_dir / "sbs_*.png"), "sbs_")
    manifest = metadata[raw_contract.RESULTS_META_KEY][clip]
    grid = raw_contract.authenticate_manifest_capture_grid(clip_dir, manifest, sorted(maps))
    if grid != raw_contract.SINGLE_HIGH_CAPTURE_GRID:
        raise ValueError("Expected a fused DAV2 + ZipDepth capture")
    raw_files = indexed_files(str(clip_dir / "raw_*.f32"), "raw_")
    raw_shape = (manifest["raw_shape"]["height"], manifest["raw_shape"]["width"])
    candidates = candidate_files(clip_dir, maps, raw_shape) if candidate else None
    if seed_depth is None and (focus or (background is None and model is None)):
        seed_depth = 0.75
    plate = None
    limits = None
    if background is not None:
        limits = depth_range(raw_files.values(), raw_shape)
        with Image.open(background) as image:
            plate = background_pair(image, size, disparity)
    if ratio is None:
        ratio = min(1.0, 512 / max(size))
    if not 0 < ratio <= 1:
        raise ValueError("Downsample ratio must be in (0, 1]")
    matte = PersonMatte(model, ratio) if model else None
    out.mkdir(parents=True, exist_ok=False)
    if plate is not None:
        as_png(plate).save(out / "plate.png")
    light = None
    for frame_id in sorted(maps):
        source_u = load_warp_mapping(maps[frame_id], shape)
        raw = load_depth(raw_files[frame_id], raw_shape)
        if limits is not None:
            depth = project_depth(raw, source_u, *limits)
            Image.fromarray(depth).save(out / f"depth_{frame_id:05d}.png")
        if limits is not None or focus:
            shutil.copyfile(originals[frame_id], out / f"original_{frame_id:05d}.png")
        if matte is None and seed_depth is None:
            continue
        source = load_rgb(frames[frame_id])
        if source.shape[:2] != size[::-1]:
            raise ValueError(f"Frame {frame_id} does not match the source geometry")
        if seed_depth is not None:
            alpha = depth_matte(raw, size, rect, seed_depth)
            save_layer(out, "surface", frame_id, source, alpha, source_u)
            if focus:
                light = ambient_light(source, alpha, rect, light)
                as_png(light * 0.58).save(out / f"ambient_{frame_id:05d}.png")
            if forward or candidate:
                shift = source_shift(source_u, alpha > 0)
                variants = [("strip", shift, 0, False), ("forward", shift, 4, False)]
                if candidates is not None:
                    direct = candidate_shift(candidates[frame_id], raw_shape, size)
                    variants.extend([("candidate", direct, 0, False), ("candidate_edge", direct, 4, False),
                                     ("guarded", direct, 4, True)])
                for name, field, inset, guard in variants:
                    rgba = project_strips(source, alpha, field, inset, guard=guard)
                    save_rgba(out / f"{name}_{frame_id:05d}.png", rgba[..., :3], rgba[..., 3:])
        if matte is not None:
            rgb, coverage = save_layer(out, "person", frame_id, *matte(source), source_u)
            if plate is not None:
                as_png(rgb + plate * (1 - coverage)).save(out / f"sbs_{frame_id:05d}.png")

    print(f"{clip}: wrote {len(maps)} stereo frames to {out}", flush=True)
    return {
        "clip": clip, "frames": sorted(maps), "capture_sha256": evidence["scored_artifact_sha256"],
        "depth_range": limits, "model_sha256": MODEL_SHA256 if model else None,
        "downsample_ratio": ratio if model else None, "background": background.name if background else None,
        "background_disparity_px": disparity, "seed_depth": seed_depth,
        "forward": forward or candidate, "candidate": candidate, "focus": focus,
    }


def save_layer(out, name, frame_id, color, alpha, source_u):
    rgb, coverage = project_person(color, alpha, source_u)
    save_rgba(out / f"{name}_{frame_id:05d}.png", rgb, coverage)
    return rgb, coverage


def save_rgba(path, rgb, coverage):
    # PNG stores straight alpha. This layer can be reused against other scenes.
    straight = np.divide(rgb, coverage, out=np.zeros_like(rgb), where=coverage > 0)
    as_png(np.dstack((straight, coverage))).save(path)


def gallery(args):
    if args.out.exists():
        raise ValueError("Choose a new output directory")
    clips = [path.resolve() for path in args.clip_dir]
    if len({path.name.casefold() for path in clips}) != len(clips):
        raise ValueError("Clip names must be distinct")
    if args.seed_depth is not None and not 0 < args.seed_depth <= 1:
        raise ValueError("Seed depth must be in (0, 1]")
    if (args.forward or args.candidate) and args.seed_depth is None:
        raise ValueError("--forward and --candidate require --seed-depth")
    entries = [preview(path, args.model, args.background, args.out, args.disparity, args.ratio,
                       args.seed_depth, args.forward, args.candidate, args.focus)
               for path in clips]
    template = Path(__file__).with_suffix(".html").read_text(encoding="utf-8")
    data = json.dumps(entries).replace("<", r"\u003c")
    (args.out / "index.html").write_text(template.replace("/*CLIPS*/[]", data), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--clip-dir", type=Path, nargs="+", required=True, help="Clip folders from completed runs")
    parser.add_argument("--model", type=Path, help="Optionally add RVM portraits with rvm_mobilenetv3_fp32.onnx")
    parser.add_argument("--seed-depth", type=float, help="Add depth-connected layers using SciPy, e.g. 0.75")
    parser.add_argument("--forward", action="store_true", help="Compare foreground strip projection with --seed-depth")
    parser.add_argument("--candidate", action="store_true", help="Include --forward and pre-limiter GPU projection")
    parser.add_argument("--background", type=Path, help="Optional SDR scene for the background comparison gallery")
    parser.add_argument("--focus", action="store_true", help="Preview Focus with video-derived ambient light")
    parser.add_argument("--out", type=Path, required=True, help="New directory outside the input and capture trees")
    parser.add_argument("--disparity", type=int, default=0, help="Background separation in pixels, positive behind")
    parser.add_argument("--ratio", type=float, help="RVM downsample ratio, default caps the long side at 512")
    args = parser.parse_args()
    try:
        gallery(args)
    except (ValueError, OSError, KeyError) as error:
        parser.error(str(error))
