#!/usr/bin/env python3
"""Fetch immutable BSP checkouts and the pinned FunctionFS source closure."""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

from common import REPO_ROOT, capture, paths, require, run


def fetch_locked(repo: str, revision: str, name: str, work: Path) -> None:
    """Preserve modified pinned trees; reject replacing a different dirty revision."""
    target = work / name
    require(bool(re.fullmatch(r"[0-9a-f]{40}", revision)), f"Invalid locked revision: {name}")
    if target.exists():
        require((target / ".git").is_dir() and not target.is_symlink(), f"Not a source checkout: {target}")
        require(capture("git", "-C", target, "remote", "get-url", "origin") == repo,
                f"Source origin differs from sources.lock: {target}")
        if capture("git", "-C", target, "rev-parse", "HEAD") == revision:
            print(f"PINNED {name} {revision}")
            return
        require(not capture("git", "-C", target, "status", "--porcelain"),
                f"Refusing to replace modified source at another revision: {target}")
    else:
        run("git", "init", target)
        run("git", "-C", target, "remote", "add", "origin", repo)
    run("git", "-C", target, "fetch", "--depth=1", "origin", revision)
    run("git", "-C", target, "checkout", "--detach", revision)
    require(capture("git", "-C", target, "rev-parse", "HEAD") == revision, f"Wrong source revision: {target}")
    print(f"PINNED {name} {revision}")


def main() -> int:
    """Fetch only sources explicitly named in sources.lock."""
    argparse.ArgumentParser(description=__doc__).parse_args()
    pins = dict(line.split("=", 1) for line in (REPO_ROOT / "sources.lock").read_text().splitlines()
                if re.match(r"^[A-Z0-9_]+=", line))
    work, _ = paths()
    work.mkdir(parents=True, exist_ok=True)
    fetch_locked(pins["KERNEL_REPO"], pins["KERNEL_REV"], "kernel-6.12", work)
    fetch_locked(pins["UBOOT_REPO"], pins["UBOOT_REV"], "u-boot-rk", work)
    run(sys.executable, REPO_ROOT / "packages/adbd/prepare.py", "--fetch-only", "--source", work / "adbd")
    print("SOURCES_VERIFICATION=PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
