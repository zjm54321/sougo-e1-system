#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Generate exact E1 A/B GPTs and a hash-pinned, IDB/trust-preserving plan."""

import argparse
import hashlib
import json
import os
from pathlib import Path

import gen_gpt

PARTITIONS = [
    ("uboot", 0x2000, 0x1000, "6c6f6700-0000-4b53-8000-1d2800000002"),
    ("trust", 0x3000, 0x1000, "6c6f6700-0000-4b53-8000-1d2800000003"),
    ("misc", 0x4000, 0x800, "6c6f6700-0000-4b53-8000-1d2800000004"),
    ("uboot_env", 0x4800, 0x800, "6c6f6700-0000-4b53-8000-1d2800000007"),
    ("resource", 0x5000, 0x2000, "6c6f6700-0000-4b53-8000-1d2800000008"),
    ("boot_a", 0x7000, 0x10000, "6c6f6700-0000-4b53-8000-1d2800000009"),
    ("boot_b", 0x17000, 0x10000, "6c6f6700-0000-4b53-8000-1d280000000a"),
    ("oem", 0x27000, 0x20000, "6c6f6700-0000-4b53-8000-1d2800000006"),
    ("log", 0x47000, 0x2000, "6c6f6700-0000-4b53-8000-1d2800000001"),
    ("rootfs_a", 0x49000, 0x400000, "b5a86557-525d-4b47-9535-c704f7e32a6a"),
    ("rootfs_b", 0x449000, 0x400000, "b5a86557-525d-4b47-9535-c704f7e32a6b"),
    ("data", 0x849000, 51933151, "d47a0000-0000-4b53-8000-1d2800000001"),
]


def file_hash(path: Path) -> str:
    """Hash an image without loading a rootfs into RAM."""
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def main() -> int:
    """Generate GPT pair and portable Windows flasher plan."""
    parser = argparse.ArgumentParser(description=__doc__)
    repo_root = Path(__file__).resolve().parents[2]
    work_dir = Path(os.environ.get("SOGOU_WORK_DIR") or os.environ.get("BUILD") or repo_root / ".work")
    out_dir = Path(os.environ.get("SOGOU_OUT_DIR") or (
        work_dir / "out" if os.environ.get("SOGOU_WORK_DIR") or os.environ.get("BUILD") else repo_root / "out"
    ))
    parser.add_argument("--out", type=Path, default=out_dir)
    parser.add_argument("--flasher", type=Path, default=Path(__file__).resolve().parent)
    args = parser.parse_args()
    out = args.out.resolve()
    flasher = args.flasher.resolve()
    gen_gpt.PARTITIONS = PARTITIONS
    primary, backup = gen_gpt.generate_gpt(True), gen_gpt.generate_gpt(False)
    parts = gen_gpt.verify_pair(primary, backup)
    expected = [(n, s, s + c - 1, g) for n, s, c, g in PARTITIONS]
    if [(p["name"], p["first_lba"], p["last_lba"], p["guid"]) for p in parts] != expected:
        raise ValueError("A/B GPT differs from exact requested partition layout")
    for name, payload in (("gpt_ab_primary.bin", primary), ("gpt_ab_backup.bin", backup)):
        (out / name).write_bytes(payload)
        (flasher / "generated" / name).write_bytes(payload)
    entries = []
    for name, start, count, _ in PARTITIONS:
        if name in ("trust", "rootfs_b"):
            continue
        filename = {
            "boot_a": "boot_slot.img", "boot_b": "boot_slot_b.img", "rootfs_a": "rootfs_a.img",
        }.get(name, f"{name}.img")
        image = out / filename
        sectors = (image.stat().st_size + 511) // 512
        if not 0 < sectors <= count:
            raise ValueError(f"Image exceeds {name} partition: {image}")
        if start < 0x2000 or (start <= 0x3FFF and start + sectors - 1 >= 0x3000):
            raise ValueError(f"Write overlaps stock IDB/trust: {name}")
        entries.append({
            "name": name, "kind": "partition", "image": f"../images/{filename}",
            "start_lba": start, "max_sectors": count, "sha256": file_hash(image),
        })
    for name, kind, start, sectors, payload in (
        ("backup_gpt", "gpt_backup", gen_gpt.BACKUP_START, 33, backup),
        ("primary_gpt", "gpt_primary", 0, 34, primary),
    ):
        filename = "gpt_ab_backup.bin" if kind == "gpt_backup" else "gpt_ab_primary.bin"
        entries.append({
            "name": name, "kind": kind, "image": f"../generated/{filename}",
            "start_lba": start, "sectors": sectors, "sha256": gen_gpt.sha256(payload),
        })
    plan = gen_gpt.make_plan(entries, "Debian 13 v3 RAUC A/B: preserve stock IDB and trust")
    # The legacy executable's optional in-memory builder is seven-partition only.
    # Use the supplied hash-pinned GPT pair; native CRC/range/pair validation remains enabled.
    plan["build_gpt"] = False
    plan["warnings"] = [
        "Repartitions eMMC and overwrites stock user data. Stock sdcard was NOT backed up.",
        "Initial flash seeds rootfs A only; boot B is populated but rootfs B becomes valid only after the first signed RAUC install.",
        "Never write stock IDB LBA 34..0x1FFF or trust LBA 0x3000..0x3FFF.",
        "data.img is a factory seed, not an OTA payload: reflashing it erases persistent SSH/network/home/files.",
    ]
    gen_gpt.write_json(flasher / "plans/debian13_ab.json", plan)
    gen_gpt.write_json(out / "gpt_ab_verification.json", {"partitions": parts, "plan": plan})
    print("A/B GPT and plan PASS: 12 partitions; IDB/trust excluded; rootfs_b excluded from factory writes.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
