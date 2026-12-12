"""Filesystem and command-line checks shared by SBS evaluation tools, without NumPy imports."""
import argparse
import ntpath
import os

CLIP_SCORING_MAX_WORKERS = 16
REPORT_SCORING_JOBS_ENV = "SBSBENCH_REPORT_SCORING_JOBS"


def scoring_jobs_arg(value):
    try:
        jobs = int(value)
    except (TypeError, ValueError) as exc:
        raise argparse.ArgumentTypeError("must be a positive integer") from exc
    if not 1 <= jobs <= CLIP_SCORING_MAX_WORKERS:
        raise argparse.ArgumentTypeError(f"must be from 1 to {CLIP_SCORING_MAX_WORKERS}")
    return jobs


def safe_path_component(value, description):
    """Names must remain single, unambiguous components on both POSIX and Windows."""
    if not isinstance(value, str) or not value or value in (".", ".."):
        raise ValueError(f"{description} must be a non-empty basename")
    if (os.path.basename(value) != value or ntpath.basename(value) != value
            or value.endswith((" ", ".")) or any(c in value for c in '\x00:<>"|?*')
            or any(ord(c) < 32 for c in value)):
        raise ValueError(f"{description} must be a basename without path separators: {value!r}")
    return value


def confined_child(root, component, description, root_name):
    """Never let a label select its parent or another cache entry via a link."""
    component = safe_path_component(component, description)
    resolved_root = os.path.realpath(os.path.abspath(root))
    path = os.path.join(resolved_root, component)
    resolved = os.path.realpath(path)
    if (os.path.normcase(resolved) != os.path.normcase(path) or os.path.islink(path)
            or getattr(os.path, "isjunction", lambda _: False)(path)):
        raise ValueError(f"{description} escapes {root_name} root or aliases another entry: {component!r}")
    return resolved
