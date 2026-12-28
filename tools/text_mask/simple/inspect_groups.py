"""Check --text-groups sidecars against their masks and list every group in source pixels, right/bottom exclusive."""

import argparse
import hashlib
import json
from pathlib import Path

import numpy as np


def read_grid(root, record, fmt):
    path = (root / record["file"]).resolve()
    if not path.is_relative_to(root) or record["format"] != fmt:
        raise ValueError(f"Unexpected sidecar {path}")
    data = path.read_bytes()
    if len(data) != record["byte_count"] or hashlib.sha256(data).hexdigest() != record["sha256"]:
        raise ValueError(f"Sidecar mismatch for {path}")
    width, height = record["size"]
    return np.frombuffer(data, "<u4").reshape(height, width)


def members(matte, grid, bits, field_size, content):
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
    # The blocks of a group that is too small are taken out as a whole. Every block that stays
    # must still have all of its marked depth cells, including dots.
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


def summarize(x, y, ids, grid, bits, minimum):
    labels, index, counts = np.unique(ids, return_inverse=True, return_counts=True)
    # Several marked pixels can share a depth cell. The cells alone decide whether a group is large enough.
    cells = np.bincount(grid.ravel(), weights=np.bitwise_count(bits).ravel())[labels].astype(np.intp)
    if (cells < minimum).any():
        raise ValueError("Undersized group")
    low = np.full((len(labels), 2), np.iinfo(np.intp).max, dtype=np.intp)
    high = np.zeros_like(low)
    points = np.column_stack((x, y))
    np.minimum.at(low, index, points)
    np.maximum.at(high, index, points)
    return [{"id": int(label), "pixels": int(count), "depth_cells": int(cell), "box": lo.tolist() + (hi + 1).tolist()}
            for label, count, cell, lo, hi in zip(labels, counts, cells, low, high)]


def frames(root):
    root = root.resolve()
    masks = json.loads((root / "text_mask_qualification.json").read_text(encoding="utf-8"))
    groups = json.loads((root / "text_groups.json").read_text(encoding="utf-8"))
    if (masks["schema"] != 12 or masks["status"] != "COMPLETE" or groups["schema"] != 3
            or masks["executable_sha256"] != groups["executable_sha256"]
            or masks["frame_count"] != len(masks["frames"])):
        raise ValueError(f"Incompatible manifests under {root}")
    keys = ("completed_frame_id", "observation_timestamp_us", "source_snapshot_sha256")
    for mask, group in zip(masks["frames"], groups["frames"], strict=True):
        selected = mask["selected_mask"]
        if (any(mask[k] != group[k] for k in keys)
                or selected["sha256"] != group["selected_mask_sha256"]):
            raise ValueError(f"Unpaired masks and labels under {root}")
        matte = read_grid(root, selected, "r32_uint_little_endian_0_1_or_2")
        grid = read_grid(root, group["labels"], "r32_uint_little_endian_block_id")
        bits = read_grid(root, group["coverage"], "r32_uint_little_endian_depth_bits_4x4")
        x, y, ids = members(matte, grid, bits, group["field_size"], group["field_content"])
        left, top, _, _ = selected["source_rect"]
        yield {"frame": group["completed_frame_id"], "size": mask["source_size"],
               "source": mask["source_file"], "field": group["field_size"], "content": group["field_content"],
               "groups": summarize(x + left, y + top, ids, grid, bits, groups["minimum_depth_cells"]),
               "removed_pixels": int(np.count_nonzero(matte) - len(ids))}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", type=Path, nargs="+", help="One or more --sbs-bench output directories")
    parser.add_argument("--out", type=Path, required=True, help="Destination JSON")
    args = parser.parse_args()
    report = [{"run": str(root), "frames": list(frames(root))} for root in args.runs]
    args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
