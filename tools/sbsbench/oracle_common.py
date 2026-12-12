"""Shared offline evaluator artifact names and model provenance, without GPU imports."""
from __future__ import annotations

import hashlib
from pathlib import Path
import re


ORACLE_FILES = {
    "raft-stereo": "raft_stereo.json",
    "sea-raft": "sea_raft_temporal.json",
    "nvidia-flip": "nvidia_flip_appearance.json",
    "apple-isqoe": "apple_isqoe.json",
}


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def repository_revision(repo: Path) -> str | None:
    """Read a detached, loose or packed revision without executing Git in the model checkout."""
    def object_id(value):
        return value if re.fullmatch(r"[0-9a-fA-F]{40}(?:[0-9a-fA-F]{24})?", value) else None

    git_dir = repo / ".git"
    try:
        if git_dir.is_file():
            link = git_dir.read_text(encoding="utf-8").strip()
            if not link.startswith("gitdir: "):
                return None
            git_dir = repo / link[8:]
        head = (git_dir / "HEAD").read_text(encoding="utf-8").strip()
        if not head.startswith("ref: "):
            return object_id(head)
        ref = head[5:]
        if (not ref.startswith("refs/") or "\\" in ref or ":" in ref or
                any(part in ("", ".", "..") for part in ref.split("/"))):
            return None
        common = git_dir / "commondir"
        if common.is_file():
            git_dir = git_dir / common.read_text(encoding="utf-8").strip()
        loose = git_dir / ref
        if loose.is_file():
            return object_id(loose.read_text(encoding="ascii").strip())
        with (git_dir / "packed-refs").open(encoding="utf-8") as packed:
            for line in packed:
                revision, _, name = line.rstrip().partition(" ")
                if name == ref:
                    return object_id(revision)
    except (OSError, UnicodeError, ValueError):
        return None
    return None
