#!/usr/bin/env python3
"""Compute daily SE1A tags and debug/release build identity from Git."""

from __future__ import annotations

import argparse
import datetime as dt
import json
import os
import re
import subprocess
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]


def git(*args: str) -> subprocess.CompletedProcess[str]:
    """Read live version metadata from this repository's tag database."""
    return subprocess.run(["git", "-C", str(REPO_ROOT), *args], text=True, capture_output=True)


def metadata(profile: str = "debug", date: str = "") -> dict[str, str]:
    """Return the canonical rootfs, OTA and Meson identity fields."""
    if profile not in ("debug", "release"):
        raise ValueError(f"Invalid profile '{profile}' (expected debug or release)")
    date = date or os.environ.get("SOGOU_DATE_YYMMDD", "")
    now = dt.datetime.now(dt.timezone.utc)
    if date:
        if not re.fullmatch(r"[0-9]{6}", date):
            raise ValueError(f"Invalid --date '{date}' (expected YYMMDD)")
        build_date = f"20{date[:2]}-{date[2:4]}-{date[4:]}"
    else:
        date, build_date = now.strftime("%y%m%d"), now.strftime("%Y-%m-%d")
    prefix = os.environ.get("SOGOU_VERSION_PREFIX", "SE1A")
    hash_tag, exact, maximum = "nogit", "", 0
    if git("rev-parse", "--is-inside-work-tree").returncode == 0:
        revision = git("rev-parse", "--short=7", "HEAD")
        hash_tag = revision.stdout.strip() if revision.returncode == 0 else "nogit"
        if git("diff", "--quiet", "--ignore-submodules", "HEAD", "--").returncode:
            hash_tag += "-dirty"
        tag_pattern = re.compile(rf"{re.escape(prefix)}\.[0-9]{{6}}\.[0-9]{{3}}")
        exact_tags = [tag for tag in git("tag", "--points-at", "HEAD").stdout.splitlines()
                      if tag_pattern.fullmatch(tag)]
        exact = max(exact_tags, default="")
        for tag in git("tag", "--list", f"{prefix}.{date}.*").stdout.splitlines():
            match = re.fullmatch(rf"{re.escape(prefix)}\.{date}\.([0-9]{{3}})", tag)
            if match:
                maximum = max(maximum, int(match[1]))
    next_tag = f"{prefix}.{date}.{maximum + 1:03d}"
    tag = os.environ.get("SOGOU_TAG_OVERRIDE") or exact or next_tag
    return {
        "tag": tag, "next_tag": next_tag, "git_hash": hash_tag, "profile": profile,
        "build_type": "user" if profile == "release" else "userdebug", "build_date": build_date,
        "build_id": os.environ.get("SOGOU_BUILD_ID_OVERRIDE") or f"{tag}-g{hash_tag}-{profile}",
    }


def export_metadata(profile: str) -> dict[str, str]:
    """Export chosen firmware identity without shell evaluation."""
    override = os.environ.get("SOGOU_BUILD_ID")
    if override:
        os.environ["SOGOU_BUILD_ID_OVERRIDE"] = override
    info = metadata(profile)
    os.environ.update(environment(info))
    return info


def environment(info: dict[str, str]) -> dict[str, str]:
    """Map identity fields to the public firmware environment contract."""
    return {f"SOGOU_{'BASE_TAG' if key == 'tag' else key.upper()}": value for key, value in info.items()}


def main() -> int:
    """Print JSON, plain identity, a selected field, or GitHub environment data."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=("debug", "release"), default=os.environ.get("SOGOU_PROFILE", "debug"))
    parser.add_argument("--date", default="")
    parser.add_argument("--field", choices=("tag", "next_tag", "git_hash", "profile", "build_type", "build_date", "build_id"))
    parser.add_argument("--format", choices=("json", "plain", "github-env"), default="json")
    args = parser.parse_args()
    info = metadata(args.profile, args.date)
    if args.field:
        print(info[args.field])
    elif args.format == "plain":
        print(info["build_id"])
    elif args.format == "github-env":
        for name, value in environment(info).items():
            print(f"{name}={value}")
        print(f"SOGOU_DATE_YYMMDD={info['build_date'].replace('-', '')[2:]}")
    else:
        print(json.dumps(info, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
