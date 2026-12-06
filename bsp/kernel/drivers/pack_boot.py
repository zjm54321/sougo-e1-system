#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Pack and verify the E1's Rockchip Android-v0 boot image and RSCE resources."""

import argparse
import hashlib
from pathlib import Path
import struct
import subprocess

BLOCK = 512
LIMIT = 20 * 1024 * 1024
CUSTOM_LOGOS = Path(__file__).resolve().parents[3] / "bsp" / "assets" / "boot_logo"


def require(condition: bool, message: str) -> None:
    """Reject a malformed artifact without depending on Python assertions."""
    if not condition:
        raise ValueError(message)


def padded(data: bytes, alignment: int) -> bytes:
    """Pad a blob to an image-format boundary."""
    return data + bytes(-len(data) % alignment)


def unpack_resource(image: bytes) -> dict[str, bytes]:
    """Read the version-zero Rockchip RSCE block table."""
    require(image[:4] == b"RSCE", "resource lacks RSCE magic")
    # Rockchip's C header aligns the uint32 entry count at byte 12.
    version, table_version, header_blocks, table_offset, entry_blocks, count = struct.unpack_from("<HHBBBxI", image, 4)
    require((version, table_version, header_blocks, entry_blocks) == (0, 0, 1, 1), "unsupported RSCE layout")
    result = {}
    for index in range(count):
        offset = (table_offset + index * entry_blocks) * BLOCK
        require(image[offset : offset + 4] == b"ENTR", "resource lacks ENTR magic")
        name = image[offset + 4 : offset + 260].split(b"\0", 1)[0].decode("ascii")
        content_offset, size = struct.unpack_from("<II", image, offset + 260)
        data = image[content_offset * BLOCK : content_offset * BLOCK + size]
        require(len(data) == size and name not in result, f"truncated/duplicate resource {name}")
        result[name] = data
    return result


def pack_resource(entries: dict[str, bytes]) -> bytes:
    """Build an RSCE v0 image with 512-byte table and payload alignment."""
    header = padded(struct.pack("<4sHHBBBxI", b"RSCE", 0, 0, 1, 1, 1, len(entries)), BLOCK)
    table = bytearray()
    payload = bytearray()
    block_offset = 1 + len(entries)
    for name, content in entries.items():
        entry = struct.pack("<4s256sII", b"ENTR", name.encode("ascii"), block_offset, len(content))
        table.extend(padded(entry, BLOCK))
        payload.extend(padded(content, BLOCK))
        block_offset += (len(content) + BLOCK - 1) // BLOCK
    return header + table + payload


def uboot_bmp(content: bytes) -> bytes:
    """Validate lossless standard RGB BMPs without changing any channel bytes."""
    require(len(content) >= 54 and content[:2] == b"BM", "invalid source BMP")
    width, height, planes, depth, compression = struct.unpack_from("<iiHHI", content, 18)
    require((width, abs(height), planes, depth, compression) == (320, 320, 1, 24, 0),
            "U-Boot source must be an uncompressed 320x320 24-bit BMP")
    offset = struct.unpack_from("<I", content, 10)[0]
    stride = (width * 3 + 3) & ~3
    require(offset >= 54 and len(content) >= offset + stride * abs(height), "truncated BMP pixels")
    # BMP's on-disk BGR encoding is standard; MADCTL 0x48 owns panel ordering.
    return content


def main() -> None:
    """Use the working boot header and custom logos, with stock logo fallback."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", required=True, type=Path)
    parser.add_argument("--dtb", required=True, type=Path)
    parser.add_argument("--reference", required=True, type=Path)
    parser.add_argument("--stock-resource", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    reference = args.reference.read_bytes()
    require(reference[:8] == b"ANDROID!", "reference lacks ANDROID! magic")
    fields = list(struct.unpack_from("<10I", reference, 8))
    require(fields[2] == 0 and fields[8:10] == [0, 0], "reference is not ramdisk-free Android v0")
    page = fields[7]
    require(page == 2048, "expected Rockchip 2048-byte Android pages")
    ref_kernel = reference[page : page + fields[0]]
    # Match the actual frame type accepted by the E1 bootloader.
    require(ref_kernel[:4] in (b"\x02\x21\x4c\x18", b"\x04\x22\x4d\x18"), "reference kernel is not LZ4")
    lz4_args = ["lz4", "-f", "-9"]
    if ref_kernel[:4] == b"\x02\x21\x4c\x18":
        lz4_args.append("-l")
    kernel = subprocess.run(
        [*lz4_args, "-c", str(args.image)], capture_output=True, check=True
    ).stdout
    stock = unpack_resource(args.stock_resource.read_bytes())
    entries = {"rk-kernel.dtb": args.dtb.read_bytes()}
    optional_bmps = ("logo_loader.bmp", "battery_0.bmp", "battery_1.bmp", "battery_2.bmp", "battery_3.bmp", "battery_4.bmp", "battery_5.bmp", "battery_fail.bmp")
    for name in ("logo.bmp", "logo_kernel.bmp", *optional_bmps):
        custom = CUSTOM_LOGOS / name
        if custom.is_file():
            content = custom.read_bytes()
            require(len(content) >= 54 and content[:2] == b"BM", f"custom {name} is not a BMP")
            width, height, planes, depth, compression = struct.unpack_from("<iiHHI", content, 18)
            require(
                (width, abs(height), planes, depth, compression) == (320, 320, 1, 24, 0),
                f"custom {name} must be an uncompressed 320x320 24-bit BMP",
            )
            pixel_offset = struct.unpack_from("<I", content, 10)[0]
            require(pixel_offset >= 54 and len(content) >= pixel_offset + 320 * 320 * 3,
                    f"custom {name} has truncated pixel data")
        elif name in stock:
            content = stock[name]
            require(content[:2] == b"BM", f"stock {name} is not a BMP")
        else:
            require(name in optional_bmps, f"missing stock {name}")
            continue
        entries[name] = uboot_bmp(content)
    resource = pack_resource(entries)
    (args.output.parent / "resource.img").write_bytes(resource)

    # Preserve all load addresses, name and command-line fields of working v0.
    header = bytearray(reference[:page])
    fields[0] = len(kernel)
    fields[4] = len(resource)
    struct.pack_into("<10I", header, 8, *fields)
    digest = hashlib.sha1()
    for content in (kernel, b"", resource):
        digest.update(content)
        digest.update(struct.pack("<I", len(content)))
    header[576:608] = digest.digest() + bytes(12)
    packed = bytes(header) + padded(kernel, page) + padded(resource, page)
    require(len(packed) <= LIMIT, f"boot image {len(packed)} exceeds 20 MiB")
    args.output.write_bytes(packed)

    # Verify serialized output, decompression, kernel version and resource data.
    actual = args.output.read_bytes()
    require(actual[:8] == b"ANDROID!", "output lacks Android magic")
    actual_fields = struct.unpack_from("<10I", actual, 8)
    kernel_offset = page
    resource_offset = page + (actual_fields[0] + page - 1) // page * page
    actual_kernel = actual[kernel_offset : kernel_offset + actual_fields[0]]
    actual_resource = actual[resource_offset : resource_offset + actual_fields[4]]
    decoded = subprocess.run(["lz4", "-d", "-c"], input=actual_kernel, capture_output=True, check=True).stdout
    require(decoded == args.image.read_bytes(), "packed kernel decompression mismatch")
    marker = b"Linux version 6.12.69"
    require(marker in decoded, "kernel does not contain Linux version 6.12.69")
    require(unpack_resource(actual_resource) == entries, "packed resource contents mismatch")
    version = decoded[decoded.index(marker) :].split(b"\0", 1)[0].decode("ascii")
    require(actual_kernel[:4] == ref_kernel[:4], "LZ4 frame type differs from reference")
    print(f"BOOT_MAGIC={actual[:8].decode()} HEADER_VERSION=0 PAGE_SIZE={page}")
    print(f"KERNEL_SIZE={len(actual_kernel)} LZ4_MAGIC={actual_kernel[:4].hex()}")
    print(version)
    print(f"RSCE_OFFSET={resource_offset} RSCE_SIZE={len(actual_resource)}")
    for name, content in unpack_resource(actual_resource).items():
        print(f"RSCE {name}: {len(content)} bytes sha256={hashlib.sha256(content).hexdigest()}")
    print(f"BOOT_SIZE={len(actual)} LIMIT={LIMIT}")
    print(f"BOOT_SHA256={hashlib.sha256(actual).hexdigest()}")
    print("BOOT_VERIFICATION=PASS")


if __name__ == "__main__":
    main()
