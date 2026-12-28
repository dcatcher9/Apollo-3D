"""What the measures share about a warp map: its dimensions, and maps that are made up.

A map gives for each output pixel the place of the source that is shown there, x and y, both 0 to 1
over the source.
"""

from __future__ import annotations

import numpy as np


def with_straight_rows(source_x, scale_y=1.0):
    """A whole map with these columns that moves nothing up or down."""
    source_x = np.asarray(source_x, dtype=np.float32)
    height = source_x.shape[0]
    rows = ((np.arange(height) + 0.5) / height - 0.5) / scale_y + 0.5
    return np.stack((source_x, np.broadcast_to(
        rows[:, None].astype(np.float32), source_x.shape)), axis=2)


def mapping_dimensions(shape):
    eye_width = int(shape.get("eye_width", 0))
    eye_height = int(shape.get("eye_height", 0))
    source_width = int(shape.get("source_width", 0))
    source_height = int(shape.get("source_height", 0))
    scale_x = float(shape.get("content_scale_x", 0.0))
    scale_y = float(shape.get("content_scale_y", 0.0))
    if min(eye_width, eye_height, source_width, source_height) <= 0:
        raise ValueError("mapping shape is missing positive eye/source dimensions")
    if not (0.0 < scale_x <= 1.0 and 0.0 < scale_y <= 1.0):
        raise ValueError("mapping shape has invalid content scale")
    return eye_width, eye_height, source_width, source_height, scale_x, scale_y
