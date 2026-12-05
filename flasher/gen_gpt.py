#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Generate and verify E1 Debian GPTs, exact stock GPT slices, and flash plans.

Only ordinary output files are written. No block-device or USB access exists.
"""

import argparse
import hashlib
import json
import os
import struct
import uuid
import zlib
from pathlib import Path

SECTOR = 512
TOTAL_SECTORS = 60620800
BACKUP_START = TOTAL_SECTORS - 33
DISK_GUID = "b5a86557-525d-4b47-9535-c704f7e32a65"
LINUX_GUID = "0fc63daf-8483-4772-8e79-3d69d8477de4"
PARTITIONS = [
    ("uboot", 0x2000, 0x1000, "6c6f6700-0000-4b53-8000-1d2800000002"),
    ("trust", 0x3000, 0x1000, "6c6f6700-0000-4b53-8000-1d2800000003"),
    ("misc", 0x4000, 0x800, "6c6f6700-0000-4b53-8000-1d2800000004"),
    ("boot", 0x4800, 0xA000, "6c6f6700-0000-4b53-8000-1d2800000005"),
    ("oem", 0xE800, 0x20000, "6c6f6700-0000-4b53-8000-1d2800000006"),
    ("log", 0x2E800, 0x2000, "6c6f6700-0000-4b53-8000-1d2800000001"),
    ("rootfs", 0x30800, BACKUP_START - 0x30800, "b5a86557-525d-4b47-9535-c704f7e32a64"),
]
DEFAULT_BACKUP = (
    Path(os.environ.get("SOGOU_STOCK_BACKUP_DIR", r".\stock_backup"))
    if os.name == "nt"
    else Path(os.environ.get("SOGOU_STOCK_BACKUP_DIR", "./stock_backup"))
)


def sha256(data: bytes) -> str:
    """Return a lowercase SHA256 digest."""
    return hashlib.sha256(data).hexdigest()


def generate_gpt(primary: bool) -> bytes:
    """Build the deterministic Debian GPT matching the C# in-memory builder."""
    entries = bytearray(128 * 128)
    for index, (name, first, count, guid) in enumerate(PARTITIONS):
        struct.pack_into(
            "<16s16sQQQ72s",
            entries,
            index * 128,
            uuid.UUID(LINUX_GUID).bytes_le,
            uuid.UUID(guid).bytes_le,
            first,
            first + count - 1,
            0,
            name.encode("utf-16-le"),
        )
    header = bytearray(SECTOR)
    struct.pack_into(
        "<8sIIIIQQQQ16sQIII",
        header,
        0,
        b"EFI PART",
        0x10000,
        92,
        0,
        0,
        1 if primary else TOTAL_SECTORS - 1,
        TOTAL_SECTORS - 1 if primary else 1,
        34,
        BACKUP_START - 1,
        uuid.UUID(DISK_GUID).bytes_le,
        2 if primary else BACKUP_START,
        128,
        128,
        zlib.crc32(entries),
    )
    struct.pack_into("<I", header, 16, zlib.crc32(header[:92]))
    if not primary:
        return bytes(entries + header)
    mbr = bytearray(SECTOR)
    struct.pack_into("<B3sB3sII", mbr, 446, 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1, TOTAL_SECTORS - 1)
    mbr[510:512] = b"\x55\xaa"
    return bytes(mbr + header + entries)


def verify_gpt(image: bytes, primary: bool) -> tuple[bytes, bytes, list[dict]]:
    """Verify header/array CRCs, geometry, protective MBR, and partition bounds."""
    if len(image) != (34 if primary else 33) * SECTOR:
        raise ValueError("GPT image length mismatch")
    header_offset = SECTOR if primary else 32 * SECTOR
    header = bytearray(image[header_offset : header_offset + SECTOR])
    fields = struct.unpack_from("<8sIIIIQQQQ16sQIII", header)
    signature, revision, size, crc, reserved, current, other, first, last, disk, array_lba, count, entry_size, array_crc = fields
    if (signature, revision, size, reserved) != (b"EFI PART", 0x10000, 92, 0):
        raise ValueError("GPT EFI PART/version/size/reserved invalid")
    struct.pack_into("<I", header, 16, 0)
    if zlib.crc32(header[:size]) != crc:
        raise ValueError("GPT header CRC32 mismatch")
    expected = (1, TOTAL_SECTORS - 1, 34, BACKUP_START - 1, 2, 128, 128) if primary else (
        TOTAL_SECTORS - 1, 1, 34, BACKUP_START - 1, BACKUP_START, 128, 128
    )
    if (current, other, first, last, array_lba, count, entry_size) != expected:
        raise ValueError("GPT geometry mismatch")
    entries = image[1024:] if primary else image[:16384]
    if zlib.crc32(entries) != array_crc:
        raise ValueError("GPT partition array CRC32 mismatch")
    if primary and (
        image[510:512] != b"\x55\xaa"
        or image[450] != 0xEE
        or struct.unpack_from("<I", image, 454)[0] != 1
        or struct.unpack_from("<I", image, 458)[0] not in (TOTAL_SECTORS - 1, 0xFFFFFFFF)
    ):
        raise ValueError("Protective MBR mismatch")
    parts = []
    for index in range(count):
        type_guid, unique, start, end, attributes, name = struct.unpack_from("<16s16sQQQ72s", entries, index * entry_size)
        if type_guid == bytes(16):
            continue
        if not 0x2000 <= start <= end < BACKUP_START:
            raise ValueError("GPT partition overlaps IDB or lies outside usable disk")
        if any(start <= p["last_lba"] and end >= p["first_lba"] for p in parts):
            raise ValueError("GPT partition overlap")
        parts.append({
            "name": name.decode("utf-16-le").split("\0", 1)[0],
            "first_lba": start,
            "last_lba": end,
            "guid": str(uuid.UUID(bytes_le=unique)),
        })
    print(f"{'Primary' if primary else 'Backup'} GPT PASS: header_crc32=0x{crc:08x} array_crc32=0x{array_crc:08x} bytes={len(image)} partitions={len(parts)}")
    return disk, entries, parts


def verify_pair(primary: bytes, backup: bytes) -> list[dict]:
    """Verify a mutually consistent GPT pair and return its partitions."""
    p_disk, p_entries, parts = verify_gpt(primary, True)
    b_disk, b_entries, b_parts = verify_gpt(backup, False)
    if (p_disk, p_entries, parts) != (b_disk, b_entries, b_parts):
        raise ValueError("Primary/backup GPT pair mismatch")
    return parts


def windows_path(path: Path) -> str:
    """Render mounted Windows reference paths for Windows flash plans."""
    text = str(path.resolve())
    if text.startswith("/mnt/") and len(text) > 7 and text[6] == "/":
        return text[5].upper() + ":\\" + text[7:].replace("/", "\\")
    return text


def write_json(path: Path, document: dict) -> None:
    """Write readable UTF-8 JSON."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(document, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def make_plan(entries: list[dict], description: str, *, build_gpt: bool = False) -> dict:
    """Build a versioned plan whose paths are relative to the plans directory."""
    return {
        "version": 1,
        "total_sectors": TOTAL_SECTORS,
        "description": description,
        "ddr": "../rk3308_471_ddr_stock_v129.bin",
        "usbplug": "../rk3308_472_usbplug_nolimit.bin",
        "build_gpt": build_gpt,
        "entries": entries,
    }


def gpt_entries(prefix: str, primary: bytes, backup: bytes) -> list[dict]:
    """Return strictly bounded backup-then-primary GPT plan entries."""
    return [
        {"name": "backup_gpt", "kind": "gpt_backup", "image": f"../generated/{prefix}_backup_gpt.bin", "start_lba": BACKUP_START, "sectors": 33, "sha256": sha256(backup)},
        {"name": "primary_gpt", "kind": "gpt_primary", "image": f"../generated/{prefix}_primary_gpt.bin", "start_lba": 0, "sectors": 34, "sha256": sha256(primary)},
    ]


def main() -> int:
    """Generate assets and plans, verifying exact stock slice provenance."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path(__file__).resolve().parent)
    parser.add_argument("--backup", type=Path, default=DEFAULT_BACKUP)
    args = parser.parse_args()
    output = args.out.resolve()
    generated = output / "generated"
    generated.mkdir(parents=True, exist_ok=True)
    primary, backup = generate_gpt(True), generate_gpt(False)
    parts = verify_pair(primary, backup)
    expected = [(name, first, first + count - 1, guid) for name, first, count, guid in PARTITIONS]
    actual = [(p["name"], p["first_lba"], p["last_lba"], p["guid"]) for p in parts]
    if actual != expected:
        raise ValueError("Debian GPT does not match requested exact partition layout")
    (generated / "debian_primary_gpt.bin").write_bytes(primary)
    (generated / "debian_backup_gpt.bin").write_bytes(backup)
    (generated / "misc_clear.img").write_bytes(bytes(0x800 * SECTOR))
    (generated / "log_clear.img").write_bytes(bytes(0x2000 * SECTOR))

    manifest = json.loads((args.backup / "meta/manifest.json").read_text(encoding="utf-8-sig"))
    if manifest["flash_total_sectors"] != TOTAL_SECTORS:
        raise ValueError("Stock manifest eMMC capacity mismatch")
    records = {r["name"]: r for r in manifest["files"]}
    head_record, tail_record = records["head_4MiB_mbr_gpt_idb"], records["tail_1MiB_backup_gpt"]
    head_path, tail_path = args.backup / head_record["path"], args.backup / tail_record["path"]
    head, tail = head_path.read_bytes(), tail_path.read_bytes()
    for record, data in [(head_record, head), (tail_record, tail)]:
        if len(data) != record["size_bytes"] or sha256(data) != record["sha256"]:
            raise ValueError(f"Stock source size/SHA256 mismatch: {record['path']}")
    if head_record["start_lba"] != 0:
        raise ValueError("Stock head does not start at LBA 0")
    stock_primary = head[:34 * SECTOR]
    tail_offset = (BACKUP_START - tail_record["start_lba"]) * SECTOR
    if tail_offset < 0 or tail_offset + 33 * SECTOR > len(tail):
        raise ValueError("Stock tail does not cover backup GPT")
    stock_backup = tail[tail_offset : tail_offset + 33 * SECTOR]
    stock_parts = verify_pair(stock_primary, stock_backup)
    manifest_parts = [(p["name"], p["first_lba"], p["last_lba"]) for p in manifest["partitions"]]
    if [(p["name"], p["first_lba"], p["last_lba"]) for p in stock_parts] != manifest_parts:
        raise ValueError("Stock GPT partitions differ from manifest")
    (generated / "stock_primary_gpt.bin").write_bytes(stock_primary)
    (generated / "stock_backup_gpt.bin").write_bytes(stock_backup)
    if (generated / "stock_primary_gpt.bin").read_bytes() != head[:17408] or (generated / "stock_backup_gpt.bin").read_bytes() != tail[tail_offset : tail_offset + 16896]:
        raise ValueError("Stock extracted bytes mismatch")
    print(f"Stock exact extraction PASS: {head_path} offset=0 length=17408 SHA256={sha256(stock_primary)}")
    print(f"Stock exact extraction PASS: {tail_path} offset={tail_offset} length=16896 SHA256={sha256(stock_backup)}")

    debian_entries = []
    for name, start, count, _ in PARTITIONS:
        if name == "trust":
            continue
        image = f"../images/{name}.img"
        entry = {"name": name, "kind": "partition", "image": image, "start_lba": start, "max_sectors": count}
        if name in ("misc", "log"):
            entry["image"] = f"../generated/{name}_clear.img"
            entry["sha256"] = sha256(bytes(count * SECTOR))
        if name == "oem":
            record = records["part:oem"]
            entry["image"] = windows_path(args.backup / record["path"])
            entry["sha256"] = record["sha256"]
        debian_entries.append(entry)
    debian_plan = make_plan(debian_entries + gpt_entries("debian", primary, backup), "Debian 13: preserve stock IDB and trust; move stock OEM to new OEM LBA", build_gpt=True)
    debian_plan["warnings"] = ["Debian changes the partition layout and overwrites stock data. Stock sdcard was NOT backed up and cannot be restored by rollback."]
    write_json(output / "plans/debian13.json", debian_plan)

    restore_entries = []
    for p in manifest["partitions"]:
        record = records.get("part:" + p["name"])
        if record is None:
            continue
        if (record["start_lba"], record["sectors"]) != (p["first_lba"], p["sectors"]):
            raise ValueError(f"Stock backup geometry mismatch: {p['name']}")
        entry = {"name": p["name"], "kind": "partition", "image": windows_path(args.backup / record["path"]), "start_lba": record["start_lba"], "sectors": record["sectors"], "max_sectors": p["sectors"], "sha256": record["sha256"]}
        if p["name"] == "trust":
            entry["allow_trust"] = True
        restore_entries.append(entry)
    restore_plan = make_plan(restore_entries + gpt_entries("stock", stock_primary, stock_backup), "Restore exact stock GPT and all backed-up partitions; IDB untouched")
    restore_plan["warnings"] = ["Stock sdcard (27.01 GiB) was skipped by the backup and is NOT restored. Original sdcard files may be lost or its filesystem damaged after Debian; do not treat rollback as full user-data recovery."]
    write_json(output / "plans/restore_stock.json", restore_plan)

    test_image = bytes((i % 251 for i in range(513)))
    (generated / "test_payload.img").write_bytes(test_image)
    test_entry = {"name": "offline_test", "kind": "partition", "image": "../generated/test_payload.img", "start_lba": 0x2000, "sectors": 2, "sha256": sha256(test_image)}
    test_plan = make_plan([test_entry] + gpt_entries("debian", primary, backup), "OFFLINE TEST ONLY", build_gpt=True)
    write_json(output / "plans/test_valid.json", test_plan)
    negative = make_plan([{**test_entry, "name": "must_reject_idb", "start_lba": 64}], "NEGATIVE OFFLINE IDB TEST")
    write_json(output / "plans/test_reject_idb.json", negative)
    report = {"total_sectors": TOTAL_SECTORS, "debian_partitions": parts, "stock_primary_sha256": sha256(stock_primary), "stock_backup_sha256": sha256(stock_backup), "stock_head_source": str(head_path), "stock_tail_source": str(tail_path), "stock_tail_slice_offset": tail_offset, "sdcard_restored": False}
    write_json(generated / "gpt_verification.json", report)
    print(f"Generated GPTs, zeroed misc/log, plans, and verification report under {output}")
    print("No USB access. Stock IDB source is read-only; only its first 34 GPT sectors were extracted.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
