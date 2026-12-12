"""Shared source and per-eye dimensions, independent of the mono or stereo raster layout."""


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
