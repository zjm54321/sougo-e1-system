#!/usr/bin/env python3
"""Verify the Sogou E1 stock Boot1 legacy U-Boot container and build evidence."""

import argparse
import hashlib
import re
import struct
from pathlib import Path

COPY_SIZE = 1024 * 1024
HEADER_SIZE = 2048
LOAD_ADDRESS = 0x00600000


def require(condition: bool, message: str) -> None:
    """Reject an image or build that violates the stock loader contract."""
    if not condition:
        raise ValueError(message)


def rk_crc32(payload: bytes) -> int:
    """Match tools/rockchip/crc32_rk.c, not the reflected Ethernet CRC."""
    table = []
    for byte in range(256):
        value = byte << 24
        for _ in range(8):
            value = ((value << 1) ^ (0x04C10DB7 if value & 0x80000000 else 0)) & 0xFFFFFFFF
        table.append(value)
    crc = 0
    for byte in payload:
        crc = table[((crc >> 24) ^ byte) & 255] ^ ((crc << 8) & 0xFFFFFFFF)
    return crc


def verify_image(path: Path, label: str) -> tuple[int, int, int]:
    """Validate both 1 MiB copies, including payload CRC and SHA-256."""
    image = path.read_bytes()
    require(len(image) == COPY_SIZE * 2, f"{label}: expected exactly 2097152 bytes")
    for index in range(2):
        offset = index * COPY_SIZE
        header = image[offset : offset + HEADER_SIZE]
        magic, version, reserved, load, size, crc, hash_len = struct.unpack_from("<8s6I", header)
        require(magic == b"LOADER  ", f"{label} copy {index}: wrong magic {magic!r}")
        require(load == LOAD_ADDRESS, f"{label} copy {index}: wrong load address {load:#x}")
        require(0 < size <= COPY_SIZE - HEADER_SIZE and size % 4 == 0, f"{label}: invalid payload size")
        require(hash_len == 32, f"{label}: expected SHA-256")
        payload = image[offset + HEADER_SIZE : offset + HEADER_SIZE + size]
        require(rk_crc32(payload) == crc, f"{label} copy {index}: rk_crc32 mismatch")
        # Versioned Rockchip images hash version and reserved0 before the address.
        prefix = header[8:16] if version else b""
        digest = hashlib.sha256(payload + prefix + struct.pack("<III", load, size, hash_len)).digest()
        require(digest == header[32:64], f"{label} copy {index}: SHA-256 mismatch")
        require(reserved == 0, f"{label}: nonzero reserved0")
        print(
            f"PASS {label} copy={index} offset={offset:#x} magic={magic!r} "
            f"load_addr={load:#010x} payload_size={size} version={version} "
            f"rk_crc32={crc:#010x} sha256={digest.hex()}"
        )
    require(image[:COPY_SIZE] == image[COPY_SIZE:], f"{label}: redundant copies differ")
    print(f"PASS {label}: {path}, size={len(image)}, identical 2 x 1048576-byte copies")
    return load, hash_len, HEADER_SIZE


def function_body(disassembly: str, symbol: str) -> str:
    """Return the objdump instruction listing of one compiled function."""
    match = re.search(
        rf"^[0-9a-f]+ <{re.escape(symbol)}>:\n(.*?)(?=^[0-9a-f]+ <|\Z)",
        disassembly,
        re.MULTILINE | re.DOTALL,
    )
    require(match is not None, f"Missing compiled function: {symbol}")
    return match.group(1)


def verify_compiled_changes(disassembly: str) -> None:
    """Check the actual AArch64 instruction sequences, not just source text."""
    for symbol in ("rk_board_init", "do_rkusb"):
        body = function_body(disassembly, symbol)
        for constant in ("#0x30000", "#0xc0000000", "#0xff220000"):
            require(constant in body, f"{symbol}: missing GPIO MMIO constant {constant}")
        # Materialized mask 0xfffeff7f clears GPIO0_C0 and GPIO0_A7.
        clear_mask = re.search(
            r"mov\s+(w\d+), #0xff7f\b.*?movk\s+\1, #0xfffe, lsl #16\b"
            r".*?and\s+w\d+, w\d+, \1\b\n[^\n]*\bstr\s+w\d+, \[x\d+\]",
            body,
            re.DOTALL,
        )
        require(clear_mask is not None, f"{symbol}: missing GPIO data clear and store")
        # Materialized mask 0x10080 makes both pins outputs.
        output_mask = re.search(
            r"mov\s+(w\d+), #0x80\b.*?movk\s+\1, #0x1, lsl #16\b"
            r".*?orr\s+w\d+, w\d+, \1\b\n[^\n]*\bstr\s+w\d+, \[x\d+(?:, #4)?\]",
            body,
            re.DOTALL,
        )
        require(output_mask is not None, f"{symbol}: missing GPIO direction set and store")
        print(f"PASS compiled {symbol}: mux writes 0x00030000/0xc0000000, GPIO0 DR/DDR masks present")

    loader = function_body(disassembly, "do_rkusb")
    for operation, immediate in (("and", "0xfffeffff"), ("orr", "0x80")):
        require(
            re.search(
                rf"{operation}\s+w\d+, w\d+, #{immediate}\b\n[^\n]*\bstr\s+w\d+, \[x\d+\]",
                loader,
            ) is not None,
            f"Loader: missing {operation} {immediate} and GPIO store",
        )
    print("PASS compiled Loader: motor bit16 LOW, red LED bit7 HIGH; cleanup clears both bits")

    reader = function_body(disassembly, "rkusb_read_sector")
    calls = re.findall(r"\bbl\s+[0-9a-f]+ <([^>]+)>", reader)
    require(calls == ["blk_dread"], f"Unexpected read-sector calls: {calls}")
    require(
        re.search(r"\b(b\.\w+|cbz|cbnz|tbz|tbnz)\s", reader) is None,
        "Compiled read-sector contains a conditional read-limit branch",
    )
    print("PASS compiled rkusb_read_sector: unconditional blk_dread, no limit branch or memset")


def main() -> None:
    """Check the packed image against stock and its patched build inputs."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, required=True)
    parser.add_argument("--stock", type=Path, required=True)
    parser.add_argument("--work-tree", type=Path, required=True)
    parser.add_argument("--disassembly", type=Path, required=True)
    args = parser.parse_args()

    stock_format = verify_image(args.stock, "stock")
    require(verify_image(args.image, "built") == stock_format, "Built/stock format mismatch")
    binary = (args.work_tree / "u-boot.bin").read_bytes()
    packed = args.image.read_bytes()
    require(packed[HEADER_SIZE : HEADER_SIZE + len(binary)] == binary, "Packed payload != u-boot.bin")
    print(f"PASS packed payload matches {args.work_tree / 'u-boot.bin'} ({len(binary)} bytes)")

    rockusb = (args.work_tree / "cmd/rockusb.c").read_text()
    require("RKUSB_READ_LIMIT_ADDR" not in rockusb, "RKUSB read limit remains")
    require("memset(buf, 0xcc" not in rockusb.lower(), "RKUSB 0xCC filler remains")
    require("ret = blk_dread(block_dev, blkstart, blkcnt, buf);" in rockusb, "Native block read missing")
    print("PASS rockusb: native blk_dread, no RKUSB_READ_LIMIT_ADDR / 0xCC filler")

    elf = (args.work_tree / "u-boot").read_bytes()
    require(elf[:6] == b"\x7fELF\x02\x01", "Expected ELF64 little-endian U-Boot")
    require(struct.unpack_from("<H", elf, 18)[0] == 183, "Expected AArch64 machine type")
    require(struct.unpack_from("<Q", elf, 24)[0] == LOAD_ADDRESS, "Unexpected ELF entry address")
    print("PASS u-boot ELF: AArch64, little-endian ELF64, entry=0x00600000")

    disassembly = args.disassembly.read_text()
    verify_compiled_changes(disassembly)
    print(f"Disassembly evidence: {args.disassembly}")


if __name__ == "__main__":
    main()
