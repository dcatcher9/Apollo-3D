"""Summarize --text-groups sidecars in source pixels, with exclusive right/bottom edges."""

import argparse
import hashlib
import json
from pathlib import Path

import numpy as np


def read_grid(root, record, fmt, dtype="<u4"):
    path = (root / record["file"]).resolve()
    if not path.is_relative_to(root) or record["format"] != fmt:
        raise ValueError(f"Unexpected sidecar {path}")
    data = path.read_bytes()
    if len(data) != record["byte_count"] or hashlib.sha256(data).hexdigest() != record["sha256"]:
        raise ValueError(f"Sidecar mismatch for {path}")
    width, height = record["size"]
    return np.frombuffer(data, dtype).reshape(height, width)


def members(matte, grid, bits, field_size, content, minimum=1):
    height, width = matte.shape
    fw, fh = field_size
    left, top, right, bottom = content
    if (not (0 <= left < right <= fw and 0 <= top < bottom <= fh)
            or grid.shape != ((fh + 3) // 4, (fw + 3) // 4) or bits.shape != grid.shape):
        raise ValueError("Unexpected depth grid dimensions")
    y, x = np.nonzero(matte)
    dx = left + (2 * x + 1) * (right - left) // (2 * width)
    dy = top + (2 * y + 1) * (bottom - top) // (2 * height)
    blocks = (dy // 4) * grid.shape[1] + dx // 4
    occupied = np.zeros(grid.size, dtype=np.uint32)
    np.bitwise_or.at(occupied, blocks, 1 << ((dy % 4) * 4 + dx % 4))
    if minimum > 1:
        # The filter may remove whole blocks. Every retained block must
        # still contain all original marked depth cells, including dots.
        occupied[grid.ravel() == 0] = 0
    if not np.array_equal(occupied, bits.ravel()):
        raise ValueError("Depth coverage differs from the selected matte")
    ids = grid.ravel()[blocks]
    keep = ids != 0
    x, y, ids = x[keep], y[keep], ids[keep]
    if not np.array_equal(occupied != 0, grid.ravel() != 0) or ids.max(initial=0) > grid.size:
        raise ValueError("Labels disagree with matte coverage or exceed the grid")
    if not np.array_equal(grid.ravel()[ids - 1], ids):
        raise ValueError("A group ID does not refer to its own root")
    return x, y, ids


def bounds(x, y, ids):
    labels, index, counts = np.unique(ids, return_inverse=True, return_counts=True)
    low = np.full((len(labels), 2), np.iinfo(np.intp).max, dtype=np.intp)
    high = np.zeros_like(low)
    points = np.column_stack((x, y))
    np.minimum.at(low, index, points)
    np.maximum.at(high, index, points)
    return [{"id": int(label), "pixels": int(count), "box": lo.tolist() + (hi + 1).tolist()}
            for label, count, lo, hi in zip(labels, counts, low, high)]


def plane(samples, width):
    """Return the current group's target and its share of per-eye displacement."""
    if not len(samples) or not np.all(np.isfinite(samples)):
        return {"plane_q": None, "weight": 0.0}
    # Nearest ranks (ceil(p*N)), no interpolation or sorting of all values.
    n = len(samples)
    lo, hi = (n - 1) // 20, (19 * n - 1) // 20
    ordered = np.partition(samples, (lo, hi))
    p05, p95 = float(ordered[lo]), float(ordered[hi])
    spread = (p95 - p05) * width
    # Equal shares at one source pixel of spread. The residual P95-P05
    # is D/(1+D²), at most half a pixel. No clock or previous group ID.
    squared = spread * spread
    weight = squared / (1.0 + squared)
    return {"plane_q": p95, "weight": weight, "p05_px": p05 * width,
            "p95_px": p95 * width, "spread_px": spread}


def pixel_depth(base, x, y, size, content):
    """Full-precision bilinear sampling at source pixel centres."""
    left, top, right, bottom = content

    def axis(p, start, extent, source, cells):
        # Match the shader's float reciprocal and multiply before interpolation.
        scale = np.float32(extent) * np.float32(1 / source)
        p = np.float32(start) + (p.astype(np.float32) + np.float32(.5)) * scale
        pos = np.clip(p - .5, 0, cells - 1)
        index = pos.astype(np.intp)
        return index, np.minimum(index + 1, cells - 1), pos - index.astype(np.float32)

    x0, x1, u = axis(x, left, right - left, size[0], base.shape[1])
    y0, y1, v = axis(y, top, bottom - top, size[1], base.shape[0])
    a = base[y0, x0] + (base[y0, x1] - base[y0, x0]) * u
    b = base[y1, x0] + (base[y1, x1] - base[y1, x0]) * u
    return a + (b - a) * v


def group_stats(items, grid, bits, minimum, base, size, content, pixels, output=None):
    # Coverage counts are only the minimum-size gate. Every marked pixel
    # contributes one sample, even if several occupy the same depth cell.
    x, y, ids = pixels
    cells = np.bincount(grid.ravel(), weights=np.bitwise_count(bits).ravel())
    order = ids.argsort(kind="stable")
    labels, counts = np.unique(ids[order], return_counts=True)
    if base is not None:
        values = pixel_depth(base, x[order], y[order], size, content)
    start = 0
    for item, label, count in zip(items, labels, counts, strict=True):
        if label != item["id"] or cells[label] < minimum:
            raise ValueError("Invalid or undersized group")
        item["depth_cells"] = int(cells[label])
        item["pixels"] = int(count)
        if base is not None:
            section = slice(start, start + count)
            samples = values[section]
            item.update(plane(samples, size[0]))
            if output is not None and item["weight"] > 0.0:
                index = order[section]
                output[y[index], x[index]] = samples + item["weight"] * (item["plane_q"] - samples)
        start += count


def verify_gpu(root, group, grid, items, size, active):
    """Validate only current labels. The GPU reuses storage for inactive slots."""
    record = group["planes"]
    path = (root / record["file"]).resolve()
    if not path.is_relative_to(root):
        raise ValueError("Plane file outside the run")
    data = path.read_bytes()
    if len(data) != (grid.size + 1) * 16 or hashlib.sha256(data).hexdigest() != record["sha256"]:
        raise ValueError("Invalid plane buffer")
    rows = np.frombuffer(data, "<u4").reshape(-1, 4)
    for item in items:
        row = rows[item["id"]]
        target, weight = row.view("<f4")[2:]
        if int(row[1]) - int(row[0]) != item["pixels"]:
            raise ValueError("GPU sample count differs from native ink coverage")
        if item["plane_q"] is not None and not np.isclose(target, item["plane_q"], rtol=0, atol=1e-8):
            raise ValueError("GPU P95 differs from the nearest rank")
        if not np.isclose(weight, item["weight"] if active else 0, atol=1e-5, rtol=0):
            raise ValueError("GPU group weight differs from the reference")
    eyes = read_grid(root, group["eyes"], "r32_float_little_endian_stacked_eyes", "<f4")
    width, height = size
    if eyes.shape != (2 * height, width) or not np.isfinite(eyes).all():
        raise ValueError("Invalid per-eye field")


def frames(root, fields_dir=None):
    root = root.resolve()
    masks = json.loads((root / "text_mask_qualification.json").read_text(encoding="utf-8"))
    groups = json.loads((root / "text_groups.json").read_text(encoding="utf-8"))
    if (masks["schema"] != 11 or masks["status"] != "COMPLETE" or groups["schema"] not in (1, 2)
            or masks["executable_sha256"] != groups["executable_sha256"]
            or masks["frame_count"] != len(masks["frames"])):
        raise ValueError(f"Incompatible manifests under {root}")
    if fields_dir is not None:
        if not groups.get("has_base"):
            raise ValueError("--fields-dir requires a --text-group-planes run")
        fields_dir.mkdir(parents=True, exist_ok=True)
    minimum = groups["minimum_depth_cells"] if groups["schema"] == 2 else 1
    if minimum < 1:
        raise ValueError("Invalid minimum depth cell count")
    keys = ("completed_frame_id", "observation_timestamp_us", "source_snapshot_sha256")
    for mask, group in zip(masks["frames"], groups["frames"], strict=True):
        selected = mask["selected_mask"]
        if (any(mask[k] != group[k] for k in keys)
                or selected["sha256"] != group["selected_mask_sha256"]):
            raise ValueError(f"Unpaired masks and labels under {root}")
        matte = read_grid(root, selected, "r32_uint_little_endian_0_1_or_2")
        grid = read_grid(root, group["labels"], "r32_uint_little_endian_block_id")
        bits = read_grid(root, group["coverage"], "r32_uint_little_endian_depth_bits_4x4")
        x, y, ids = members(matte, grid, bits, group["field_size"], group["field_content"], minimum)
        base = None
        if groups.get("has_base"):
            base = read_grid(root, group["base"], "r32_float_little_endian_base_q", "<f4")
            if list(base.shape[::-1]) != group["field_size"]:
                raise ValueError("Base field size mismatch")
        left, top, _, _ = selected["source_rect"]
        x += left
        y += top
        items = bounds(x, y, ids)
        size = mask["source_size"]
        output = None
        if fields_dir is not None:
            py, px = np.ogrid[:size[1], :size[0]]
            output = pixel_depth(base, px, py, size, group["field_content"]).astype("<f4")
        group_stats(items, grid, bits, minimum, base, size, group["field_content"], (x, y, ids), output)
        if "planes" in group:
            verify_gpu(root, group, grid, items, size, mask["branch"] == "active")
        info = {"frame": group["completed_frame_id"], "size": mask["source_size"],
                "source": mask["source_file"], "field": group["field_size"],
                "content": group["field_content"], "groups": items,
                "removed_pixels": int(np.count_nonzero(matte) - len(ids))}
        if output is not None:
            path = fields_dir / f"frame_{group['completed_frame_id']:05d}.npy"
            np.save(path, output, allow_pickle=False)
            info["target_field"] = str(path)
        yield info, x, y, ids


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", type=Path, nargs="+", help="One or more --sbs-bench output directories")
    parser.add_argument("--out", type=Path, required=True, help="Destination JSON")
    parser.add_argument("--fields-dir", type=Path,
                        help="Also write the experimental per-texel target field for one run")
    args = parser.parse_args()
    if args.fields_dir is not None and len(args.runs) != 1:
        parser.error("--fields-dir takes one run at a time")
    report = [{"run": str(root), "frames": [frame for frame, *_ in frames(root, args.fields_dir)]}
              for root in args.runs]
    args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
