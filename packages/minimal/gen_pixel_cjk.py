#!/usr/bin/env python3
"""Generate pixel_cjk.h: 1-bit 16x16 retro pixel-art CJK glyphs + 8x16 ASCII font.

Extracts hand-crafted 1-bit 16x16 embedded bitmaps (EBDT/EBLC strike) from
SimSun (simsun.ttc) when available, with a crisp 1-bit Pillow monochrome
fallback for any system font. Zero runtime dependencies in the generated C header.
"""
from __future__ import annotations

import os
import sys
from pathlib import Path

# All non-ASCII characters required by Sogou E1 Minimal Mode UI (+ common status extras).
CHARSET = (
    "极简模式"
    "待机录音中已暂停保存异常"
    "剩标记通道"
    "键开始止长按电源退出双击休眠"
    "音量返回完整系统安全关机短取消"
    "错故障满充电空间分秒时单核低功耗"
    "·●"
)

FONT_CANDIDATES = [
    "/mnt/c/Windows/Fonts/simsun.ttc",
    "/mnt/c/Windows/Fonts/simsunb.ttf",
    "/mnt/c/Windows/Fonts/msyhbd.ttc",
    "/usr/share/fonts/truetype/noto/NotoSansCJK-Bold.ttc",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc",
]


def extract_ebdt_16x16(font_path: Path, chars: list[str]) -> dict[int, list[int]]:
    """Extract authentic 1-bit 16x16 embedded bitmap strikes from an OpenType/TTC font."""
    try:
        from fontTools.ttLib import TTCollection, TTFont
    except ImportError:
        return {}

    if not font_path.is_file():
        return {}

    fonts = TTCollection(str(font_path)).fonts if font_path.suffix.lower() == ".ttc" else [TTFont(str(font_path))]
    result: dict[int, list[int]] = {}

    for font in fonts:
        if "EBLC" not in font or "EBDT" not in font:
            continue
        cmap = font.getBestCmap() or {}
        eblc = font["EBLC"]
        ebdt = font["EBDT"]
        strike_idx = None
        for idx, strike in enumerate(eblc.strikes):
            bst = strike.bitmapSizeTable
            if bst.ppemX == 16 and bst.ppemY == 16 and bst.bitDepth == 1:
                strike_idx = idx
                break
        if strike_idx is None:
            continue

        strike_data = ebdt.strikeData[strike_idx]
        for ch in chars:
            cp = ord(ch)
            if cp in result:
                continue
            gname = cmap.get(cp)
            if not gname or gname not in strike_data:
                continue
            glyph = strike_data[gname]
            metrics = glyph.metrics
            w = metrics.width
            h = metrics.height
            bx = getattr(metrics, "BearingX", 0)
            by = getattr(metrics, "BearingY", 14)
            # SimSun 16x16 strike uses ascender=14, descender=-2.
            top = 14 - by
            left = bx
            rows = [0] * 16
            data = glyph.imageData
            fmt = type(glyph).__name__
            if "BitAligned" in fmt:
                bit_idx = 0
                for r in range(h):
                    for c in range(w):
                        bit = (data[bit_idx >> 3] >> (7 - (bit_idx & 7))) & 1
                        bit_idx += 1
                        if bit:
                            rr = top + r
                            cc = left + c
                            if 0 <= rr < 16 and 0 <= cc < 16:
                                rows[rr] |= 1 << (15 - cc)
            else:
                row_bytes = (w + 7) // 8
                for r in range(h):
                    for c in range(w):
                        bit = (data[r * row_bytes + (c >> 3)] >> (7 - (c & 7))) & 1
                        if bit:
                            rr = top + r
                            cc = left + c
                            if 0 <= rr < 16 and 0 <= cc < 16:
                                rows[rr] |= 1 << (15 - cc)
            if any(rows):
                result[cp] = rows
    return result


def rasterize_pillow_16x16(font_path: Path, chars: list[str], existing: dict[int, list[int]]) -> dict[int, list[int]]:
    """Fallback crisp 1-bit rasterizer using Pillow with threshold tuning."""
    missing = [ch for ch in chars if ord(ch) not in existing]
    if not missing or not font_path.is_file():
        return existing

    from PIL import Image, ImageDraw, ImageFont

    font = ImageFont.truetype(str(font_path), 16)
    for ch in missing:
        cp = ord(ch)
        img = Image.new("L", (16, 16), 0)
        draw = ImageDraw.Draw(img)
        bbox = draw.textbbox((0, 0), ch, font=font)
        gw = bbox[2] - bbox[0]
        gh = bbox[3] - bbox[1]
        ox = (16 - gw) // 2 - bbox[0]
        oy = (16 - gh) // 2 - bbox[1]
        draw.text((ox, oy), ch, fill=255, font=font)
        rows = [0] * 16
        for y in range(16):
            bits = 0
            for x in range(16):
                if img.getpixel((x, y)) >= 116:
                    bits |= 1 << (15 - x)
            rows[y] = bits
        if any(rows):
            existing[cp] = rows
    return existing


# Crisp hand-crafted 8x16 1-bit pixel ASCII glyphs (rows 3..13 cap height,
# aligned cleanly with 16x16 CJK baseline at row 13..14).
ASCII_PATTERNS: dict[str, list[str]] = {
    " ": ["........"] * 16,
    "!": [
        "........", "........", "........", "...##...", "...##...", "...##...",
        "...##...", "...##...", "...##...", "...##...", "........", "...##...",
        "...##...", "........", "........", "........",
    ],
    "%": [
        "........", "........", "........", ".##...#.", ".##..#..", "....#...",
        "...#....", "...#....", "..#.....", ".#...##.", "#....##.", "........",
        "........", "........", "........", "........",
    ],
    "+": [
        "........", "........", "........", "........", "........", "...#....",
        "...#....", ".#####..", "...#....", "...#....", "........", "........",
        "........", "........", "........", "........",
    ],
    "-": [
        "........", "........", "........", "........", "........", "........",
        "........", ".#####..", "........", "........", "........", "........",
        "........", "........", "........", "........",
    ],
    ".": [
        "........", "........", "........", "........", "........", "........",
        "........", "........", "........", "........", "..##....", "..##....",
        "........", "........", "........", "........",
    ],
    "/": [
        "........", "........", "........", ".....#..", ".....#..", "....#...",
        "...#....", "...#....", "..#.....", ".#......", ".#......", "#.......",
        "#.......", "........", "........", "........",
    ],
    ":": [
        "........", "........", "........", "........", "........", "..##....",
        "..##....", "........", "........", "........", "..##....", "..##....",
        "........", "........", "........", "........",
    ],
    "0": [
        "........", "........", "........", "..####..", ".#....#.", "#....##.",
        "#...#.#.", "#..#..#.", "#.#...#.", "##....#.", ".#....#.", "..####..",
        "........", "........", "........", "........",
    ],
    "1": [
        "........", "........", "........", "...#....", "..##....", ".#.#....",
        "...#....", "...#....", "...#....", "...#....", "...#....", ".#####..",
        "........", "........", "........", "........",
    ],
    "2": [
        "........", "........", "........", ".#####..", "#.....#.", "......#.",
        ".....#..", "...##...", "..#.....", ".#......", "#.......", "#######.",
        "........", "........", "........", "........",
    ],
    "3": [
        "........", "........", "........", ".#####..", "#.....#.", "......#.",
        "......#.", "..####..", "......#.", "......#.", "#.....#.", ".#####..",
        "........", "........", "........", "........",
    ],
    "4": [
        "........", "........", "........", "....##..", "...#.#..", "..#..#..",
        ".#...#..", "#....#..", "#######.", ".....#..", ".....#..", ".....#..",
        "........", "........", "........", "........",
    ],
    "5": [
        "........", "........", "........", "#######.", "#.......", "#.......",
        "######..", "......#.", "......#.", "......#.", "#.....#.", ".#####..",
        "........", "........", "........", "........",
    ],
    "6": [
        "........", "........", "........", "..####..", ".#......", "#.......",
        "######..", "#.....#.", "#.....#.", "#.....#.", "#.....#.", ".#####..",
        "........", "........", "........", "........",
    ],
    "7": [
        "........", "........", "........", "#######.", "......#.", ".....#..",
        "....#...", "...#....", "...#....", "..#.....", "..#.....", "..#.....",
        "........", "........", "........", "........",
    ],
    "8": [
        "........", "........", "........", ".#####..", "#.....#.", "#.....#.",
        "#.....#.", ".#####..", "#.....#.", "#.....#.", "#.....#.", ".#####..",
        "........", "........", "........", "........",
    ],
    "9": [
        "........", "........", "........", ".#####..", "#.....#.", "#.....#.",
        "#.....#.", ".######.", "......#.", "......#.", ".....#..", ".####...",
        "........", "........", "........", "........",
    ],
    "A": [
        "........", "........", "........", "..###...", ".#...#..", "#.....#.",
        "#.....#.", "#######.", "#.....#.", "#.....#.", "#.....#.", "#.....#.",
        "........", "........", "........", "........",
    ],
    "B": [
        "........", "........", "........", "######..", "#.....#.", "#.....#.",
        "#.....#.", "######..", "#.....#.", "#.....#.", "#.....#.", "######..",
        "........", "........", "........", "........",
    ],
    "C": [
        "........", "........", "........", "..####..", ".#....#.", "#.......",
        "#.......", "#.......", "#.......", "#.......", ".#....#.", "..####..",
        "........", "........", "........", "........",
    ],
    "G": [
        "........", "........", "........", "..####..", ".#....#.", "#.......",
        "#.......", "#..####.", "#.....#.", "#.....#.", ".#....#.", "..####..",
        "........", "........", "........", "........",
    ],
    "H": [
        "........", "........", "........", "#.....#.", "#.....#.", "#.....#.",
        "#.....#.", "#######.", "#.....#.", "#.....#.", "#.....#.", "#.....#.",
        "........", "........", "........", "........",
    ],
    "K": [
        "........", "........", "........", "#....#..", "#...#...", "#..#....",
        "#.#.....", "##......", "#.#.....", "#..#....", "#...#...", "#....#..",
        "........", "........", "........", "........",
    ],
    "M": [
        "........", "........", "........", "#.....#.", "##...##.", "#.#.#.#.",
        "#..#..#.", "#.....#.", "#.....#.", "#.....#.", "#.....#.", "#.....#.",
        "........", "........", "........", "........",
    ],
    "V": [
        "........", "........", "........", "#.....#.", "#.....#.", "#.....#.",
        "#.....#.", "#.....#.", ".#...#..", ".#...#..", "..#.#...", "...#....",
        "........", "........", "........", "........",
    ],
    "O": [
        "........", "........", "........", "..###...", ".#...#..", "#.....#.",
        "#.....#.", "#.....#.", "#.....#.", "#.....#.", ".#...#..", "..###...",
        "........", "........", "........", "........",
    ],
    "L": [
        "........", "........", "........", "#.......", "#.......", "#.......",
        "#.......", "#.......", "#.......", "#.......", "#.......", "#######.",
        "........", "........", "........", "........",
    ],
    "h": [
        "........", "........", "........", "#.......", "#.......", "#.......",
        "#.####..", "##....#.", "#.....#.", "#.....#.", "#.....#.", "#.....#.",
        "........", "........", "........", "........",
    ],
    "k": [
        "........", "........", "........", "#.......", "#.......", "#.......",
        "#...#...", "#..#....", "###.....", "#..#....", "#...#...", "#....#..",
        "........", "........", "........", "........",
    ],
    "m": [
        "........", "........", "........", "........", "........", "........",
        "##.##...", "#.#..#..", "#.#..#..", "#.#..#..", "#.#..#..", "#.#..#..",
        "........", "........", "........", "........",
    ],
    "s": [
        "........", "........", "........", "........", "........", "........",
        ".#####..", "#.......", ".####...", ".....#..", ".....#..", "#####...",
        "........", "........", "........", "........",
    ],
    "z": [
        "........", "........", "........", "........", "........", "........",
        "######..", "....#...", "...#....", "..#.....", ".#......", "######..",
        "........", "........", "........", "........",
    ],
    "[": [
        "........", "........", "..###...", "..#.....", "..#.....", "..#.....",
        "..#.....", "..#.....", "..#.....", "..#.....", "..#.....", "..#.....",
        "..###...", "........", "........", "........",
    ],
    "]": [
        "........", "........", "..###...", "....#...", "....#...", "....#...",
        "....#...", "....#...", "....#...", "....#...", "....#...", "....#...",
        "..###...", "........", "........", "........",
    ],
}

# Custom 8x14 bold geometric tabular numerals for giant OLED timer (2px strokes,
# chamfered corners -> razor sharp at 4x scale = 32x56 px per digit).
TIMER_PATTERNS: dict[str, list[str]] = {
    "0": [
        ".######.",
        "########",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "########",
        ".######.",
    ],
    "1": [
        "....##..",
        "...###..",
        "..####..",
        ".##.##..",
        "....##..",
        "....##..",
        "....##..",
        "....##..",
        "....##..",
        "....##..",
        "....##..",
        "....##..",
        ".######.",
        ".######.",
    ],
    "2": [
        ".######.",
        "########",
        "##....##",
        "......##",
        "......##",
        ".....###",
        ".######.",
        "#######.",
        "##......",
        "##......",
        "##......",
        "##......",
        "########",
        "########",
    ],
    "3": [
        ".######.",
        "########",
        "##....##",
        "......##",
        "......##",
        "......##",
        "..#####.",
        "..#####.",
        "......##",
        "......##",
        "......##",
        "##....##",
        "########",
        ".######.",
    ],
    "4": [
        ".....##.",
        "....###.",
        "...####.",
        "..##.##.",
        ".##..##.",
        "##...##.",
        "##...##.",
        "########",
        "########",
        ".....##.",
        ".....##.",
        ".....##.",
        ".....##.",
        ".....##.",
    ],
    "5": [
        "########",
        "########",
        "##......",
        "##......",
        "##......",
        "#######.",
        "########",
        "......##",
        "......##",
        "......##",
        "......##",
        "##....##",
        "########",
        ".######.",
    ],
    "6": [
        ".######.",
        "########",
        "##....##",
        "##......",
        "##......",
        "#######.",
        "########",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "########",
        ".######.",
    ],
    "7": [
        "########",
        "########",
        "##....##",
        "......##",
        ".....##.",
        ".....##.",
        "....##..",
        "....##..",
        "...##...",
        "...##...",
        "...##...",
        "...##...",
        "...##...",
        "...##...",
    ],
    "8": [
        ".######.",
        "########",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        ".######.",
        ".######.",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "########",
        ".######.",
    ],
    "9": [
        ".######.",
        "########",
        "##....##",
        "##....##",
        "##....##",
        "##....##",
        "########",
        ".#######",
        "......##",
        "......##",
        "......##",
        "##....##",
        "########",
        ".######.",
    ],
    ":": [
        "........",
        "........",
        "........",
        "...##...",
        "...##...",
        "........",
        "........",
        "........",
        "........",
        "...##...",
        "...##...",
        "........",
        "........",
        "........",
    ],
}


def pack_rows_8(pattern: list[str]) -> list[int]:
    out = []
    for line in pattern:
        assert len(line) == 8, f"Expected 8 cols, got {len(line)}: {line!r}"
        v = 0
        for x, ch in enumerate(line):
            if ch == "#":
                v |= 1 << (7 - x)
        out.append(v)
    return out


def main() -> int:
    unique_chars = sorted(set(CHARSET), key=ord)
    glyphs: dict[int, list[int]] = {}

    font_env = os.environ.get("PIXEL_CJK_FONT")
    candidates = ([Path(font_env)] if font_env else []) + [Path(p) for p in FONT_CANDIDATES]

    used_source = None
    for path in candidates:
        if not path.is_file():
            continue
        found = extract_ebdt_16x16(path, unique_chars)
        if found:
            for cp, rows in found.items():
                glyphs.setdefault(cp, rows)
            if used_source is None:
                used_source = f"EBDT 16x16 ({path.name})"
        if len(glyphs) == len(unique_chars):
            break

    # Fallback rasterization if any glyph wasn't in EBDT.
    if len(glyphs) < len(unique_chars):
        for path in candidates:
            if not path.is_file():
                continue
            glyphs = rasterize_pillow_16x16(path, unique_chars, glyphs)
            if used_source is None:
                used_source = f"Pillow 1-bit ({path.name})"
            if len(glyphs) == len(unique_chars):
                break

    missing = [ch for ch in unique_chars if ord(ch) not in glyphs]
    if missing:
        print(f"ERROR: {len(missing)} missing glyphs: {''.join(missing)}", file=sys.stderr)
        return 1

    # Also tweak U+00B7 ('·') to be a crisp 2x2 centered middle dot inside an 8px advance (cols 3..4, rows 7..8).
    glyphs[0x00B7] = [0] * 16
    glyphs[0x00B7][7] = 0x1800
    glyphs[0x00B7][8] = 0x1800

    # Tweak U+25CF ('●') to be a razor-sharp 10x10 chamfered retro OLED recording dot (centered in 16x16).
    dot_pat = [
        "................",
        "................",
        "................",
        ".....######.....",
        "....########....",
        "...##########...",
        "...##########...",
        "...##########...",
        "...##########...",
        "...##########...",
        "...##########...",
        "....########....",
        ".....######.....",
        "................",
        "................",
        "................",
    ]
    glyphs[0x25CF] = [int(r.replace("#", "1").replace(".", "0"), 2) for r in dot_pat]

    out_path = Path(__file__).resolve().parent / "pixel_cjk.h"
    lines: list[str] = [
        "/* Generated by gen_pixel_cjk.py — DO NOT EDIT BY HAND.",
        f" * Source: {used_source or 'embedded'} | {len(glyphs)} 16x16 1-bit CJK/symbol glyphs + 8x16 ASCII + 8x14 timer.",
        " * Zero runtime dependencies, zero malloc. SPDX-License-Identifier: MIT",
        " */",
        "#ifndef SOGOU_PIXEL_CJK_H",
        "#define SOGOU_PIXEL_CJK_H",
        "",
        "#include <stdint.h>",
        "",
        "typedef struct {",
        "    uint32_t cp;",
        "    uint16_t rows[16];",
        "} PixelGlyph16;",
        "",
        "typedef struct {",
        "    uint8_t ch;",
        "    uint8_t width;",
        "    uint8_t rows[16];",
        "} PixelAscii16;",
        "",
        "static const PixelGlyph16 PIXEL_CJK_GLYPHS[] = {",
    ]

    for ch in unique_chars:
        cp = ord(ch)
        rows = glyphs[cp]
        hex_rows = ",".join(f"0x{r:04x}" for r in rows)
        lines.append(f"    {{0x{cp:04x}, {{{hex_rows}}}}}, /* {ch} */")

    lines += [
        "};",
        "",
        "#define PIXEL_CJK_COUNT (sizeof(PIXEL_CJK_GLYPHS) / sizeof(PIXEL_CJK_GLYPHS[0]))",
        "",
        "static const PixelAscii16 PIXEL_ASCII_GLYPHS[] = {",
    ]

    for ch in sorted(ASCII_PATTERNS.keys(), key=ord):
        packed = pack_rows_8(ASCII_PATTERNS[ch])
        # Compact advance widths for punctuation vs tabular digits/letters.
        if ch == " ":
            width = 5
        elif ch in ".:!":
            width = 5
        elif ch in "[]":
            width = 6
        else:
            width = 8
        hex_rows = ",".join(f"0x{r:02x}" for r in packed)
        label = "space" if ch == " " else ("slash" if ch == "/" else ch)
        lines.append(f"    {{{ord(ch)}, {width}, {{{hex_rows}}}}}, /* {label} */")

    lines += [
        "};",
        "",
        "#define PIXEL_ASCII_COUNT (sizeof(PIXEL_ASCII_GLYPHS) / sizeof(PIXEL_ASCII_GLYPHS[0]))",
        "",
        "/* 8x14 bold geometric tabular digits '0'-'9' (indices 0..9) and ':' (index 10). */",
        "static const uint8_t PIXEL_TIMER_GLYPHS[11][14] = {",
    ]

    for idx, ch in enumerate("0123456789:"):
        packed = pack_rows_8(TIMER_PATTERNS[ch])
        hex_rows = ",".join(f"0x{r:02x}" for r in packed)
        lines.append(f"    {{{hex_rows}}}, /* {ch} */")

    lines += [
        "};",
        "",
        "#endif /* SOGOU_PIXEL_CJK_H */",
        "",
    ]

    out_path.write_text("\n".join(lines), encoding="utf-8")
    print(f"Generated {out_path} ({len(glyphs)} CJK glyphs, {len(ASCII_PATTERNS)} ASCII glyphs, 0 missing) from {used_source}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
