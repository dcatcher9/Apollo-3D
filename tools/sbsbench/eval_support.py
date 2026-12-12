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


def _contains_path(parent, child):
    parent, child = (os.path.normcase(os.path.realpath(os.path.abspath(path)))
                     for path in (parent, child))
    try:
        return os.path.commonpath((parent, child)) == parent
    except ValueError:  # Different Windows drives.
        return False


def require_distinct_results(control, treatment):
    """A report needs two independent pieces of evidence, even for an A/A check."""
    if (_contains_path(control, treatment) or _contains_path(treatment, control)
            or (os.path.exists(control) and os.path.exists(treatment)
                and os.path.samefile(control, treatment))):
        raise ValueError("control and treatment must be distinct, non-overlapping paths")


def validate_report_paths(control, treatment, report):
    """Protect the control before any harness output, cleanup or report write."""
    require_distinct_results(control, treatment)
    control_results = os.path.join(control, "results.json")
    treatment_results = os.path.join(treatment, "results.json")
    if not os.path.isfile(control_results):
        raise ValueError(f"report control has no results.json: {control}")
    require_distinct_results(control_results, treatment_results)
    decision = os.path.join(os.path.dirname(os.path.abspath(report)), "decision.json")
    for output in (report, decision):
        if _contains_path(control, output):
            raise ValueError(f"report output would modify control: {output}")
        require_distinct_results(control_results, output)
        require_distinct_results(treatment_results, output)
    require_distinct_results(report, decision)
