"""Check the literal matte and alpha from one or more file-fed qualification runs."""

import argparse
import hashlib
import json
from pathlib import Path

import numpy as np


def read_plane(root, binding, filename, size):
    path = root / filename
    if binding["file"] != path.relative_to(root.parents[1]).as_posix():
        raise ValueError(f"{path}: unexpected plane binding")
    data = path.read_bytes()
    if (binding["size"] != size or len(data) != size[0] * size[1] * 4
            or binding["byte_count"] != len(data)
            or binding["sha256"] != hashlib.sha256(data).hexdigest()):
        raise ValueError(f"{path}: invalid dimensions, length or digest")
    return np.frombuffer(data, dtype="<u4")


def check(directory):
    manifest = json.loads((directory / "text_mask_qualification.json").read_bytes())
    frames = manifest["frames"]
    if (manifest["schema"] != 9 or manifest["status"] != "COMPLETE"
            or not frames or len(frames) != manifest["frame_count"]):
        raise ValueError(f"{directory}: incomplete qualification")
    cutoff = manifest["model"]["cutoff_alpha8"]
    counts = np.zeros(3, dtype=np.int64)
    for frame in frames:
        frame_id = frame["source_file_id"]
        if not frame_id.isascii() or not frame_id.isdecimal():
            raise ValueError(f"{directory}: invalid frame ID")
        root = directory / "text-mask" / f"frame_{frame_id}"
        size = frame["source_size"]
        binding = frame["selected_mask"]
        matte = read_plane(root, binding, "selected.u32", size)
        alpha = read_plane(root, frame["alpha8"], "alpha8.u32", size)
        if binding["format"] != "r32_uint_little_endian_0_1_or_2":
            raise ValueError(f"{root}: unexpected matte format {binding['format']}")
        if matte.max() > 2 or alpha.max() > 255 or not np.array_equal(matte != 0, alpha >= cutoff):
            raise ValueError(f"{root}: matte and opacity disagree or are out of range")
        counts += np.bincount(matte, minlength=3)
    return counts


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directories", type=Path, nargs="+")
    parser.add_argument("--require-line", action="store_true")
    args = parser.parse_args()
    totals = sum(check(directory) for directory in args.directories)
    print(f"Unprotected {totals[0]}, text {totals[1]}, line only {totals[2]}")
    if args.require_line and not totals[2]:
        parser.error("no line-only pixels in these runs")
