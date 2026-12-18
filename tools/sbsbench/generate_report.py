#!/usr/bin/env python3
"""Windows-safe parallel entry point for the authenticated SBS HTML report.

``build_report.py`` keeps its helpers at module scope, where focused tests inspect them, and builds
the report in ``build_report.main``. Import it only below this guarded entry point, after the
process backend has been selected: Windows process-pool children re-run this file as
``__mp_main__``, skip the guard, and can then execute sbsbench workers without constructing the
report.
"""
import argparse
import os
import sys


from eval_support import REPORT_SCORING_JOBS_ENV, scoring_jobs_arg as _positive_job_count
from eval_support import CLIP_SCORING_MAX_WORKERS as REPORT_SCORING_MAX_JOBS


def report_scoring_options(argv):
    """Return verification concurrency and report arguments with that option removed."""
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--scoring-jobs", type=_positive_job_count)
    options, remaining = parser.parse_known_args(argv)
    jobs = (options.scoring_jobs if options.scoring_jobs is not None else
            min(8, os.cpu_count() or 1, REPORT_SCORING_MAX_JOBS))
    return jobs, remaining


def report_scoring_jobs(argv):
    """Read verification concurrency without exposing parser details to callers/tests."""
    return report_scoring_options(argv)[0]


def main():
    scoring_jobs, report_arguments = report_scoring_options(sys.argv[1:])
    # Use a report-only environment handoff so the guarded Windows launcher resolves and removes
    # the option before the report binds its three positional paths.
    os.environ[REPORT_SCORING_JOBS_ENV] = str(scoring_jobs)
    os.environ["SBSBENCH_SPATIAL_BACKEND"] = "process"
    # Import only after the environment above is set: the report's modules read it.
    import build_report  # noqa: E402
    build_report.main(report_arguments)


if __name__ == "__main__":
    main()
