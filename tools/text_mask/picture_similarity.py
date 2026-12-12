"""The same host-sized thumbnails and strict max-difference rule for packing and splitting."""
import cv2
import numpy as np

import elements as E


def read_rgb(path):
    data = np.fromfile(str(path), np.uint8)
    im = cv2.imdecode(data, cv2.IMREAD_COLOR) if data.size else None
    if im is None:
        raise ValueError(f'cannot read {path}')
    return cv2.cvtColor(im, cv2.COLOR_BGR2RGB)


def thumbnail(rgb):
    """48x27 grey levels, after the host's area mean at the source's own network shape."""
    grey = E.net_picture(rgb).mean(axis=2, dtype=np.float32)
    return cv2.resize(grey, (48, 27), interpolation=cv2.INTER_AREA)


def matches(query, others, threshold):
    """Indices and exact distances below threshold, in input order.

    A mismatch at any sampled pixel rules out a match. Check every pixel of every
    survivor, in bounded blocks even for runs of thousands of identical frames.
    """
    delta = np.abs(others[:, 2::6, 3::12] - query[2::6, 3::12])
    indices = np.flatnonzero(delta.max(axis=(1, 2)) < threshold)
    distances = np.empty(len(indices), dtype=np.float32)
    for start in range(0, len(indices), 256):
        block = slice(start, start + 256)
        diff = others[indices[block]]  # advanced indexing makes a private copy
        diff -= query
        np.abs(diff, out=diff)
        distances[block] = diff.max(axis=(1, 2))
    keep = distances < threshold
    return indices[keep], distances[keep]
