#!/usr/bin/env python3
"""Generate 4-bpp anti-aliased Wear OS 6 M3 Expressive LVGL 9.2 fonts:
  - Outfit geometric numerals: font_num_28, font_num_36, font_num_42, font_num_50, font_num_116
  - Source Han Sans SC CJK:    font_cjk_12, font_cjk_14, font_cjk_15, font_cjk_16,
                               font_cjk_17, font_cjk_18, font_cjk_20, font_cjk_22
  - Official Google Material Symbols Rounded (8x SSAA):
                               font_icon_16, font_icon_20, font_icon_22,
                               font_icon_26, font_icon_28, font_icon_38
Outputs packages/ui/libm3/font_cjk.h and packages/ui/libm3/font_cjk.c.
"""

import base64
import glob
import io
import os
import re
import sys
import urllib.request
from PIL import Image, ImageDraw, ImageFont

UI_DIR = os.path.dirname(os.path.abspath(__file__))
OUT_DIR = os.path.join(UI_DIR, "libm3")
ASSETS_DIR = os.path.join(UI_DIR, "assets")
REPO_ROOT = os.path.dirname(os.path.dirname(UI_DIR))
WORK_DIR = os.environ.get("SOGOU_WORK_DIR", os.path.join(REPO_ROOT, ".work"))
LANE1_HTML = os.environ.get("SOGOU_FONT_HTML", os.path.join(ASSETS_DIR, "v51_lane1.html"))
MAT_CACHE_DIR = os.environ.get("SOGOU_FONT_CACHE", os.path.join(WORK_DIR, "material-symbols"))
MAT_VAR_TTF = os.path.join(MAT_CACHE_DIR, "MaterialSymbolsRounded.ttf")
MAT_STATIC_TTF = os.path.join(MAT_CACHE_DIR, "MaterialSymbolsRounded-500-Fill.ttf")
MAT_CODEPOINTS = os.path.join(MAT_CACHE_DIR, "MaterialSymbolsRounded.codepoints")

MAT_TTF_URL = (
    "https://github.com/google/material-design-icons/raw/master/variablefont/"
    "MaterialSymbolsRounded%5BFILL%2CGRAD%2Copsz%2Cwght%5D.ttf"
)
MAT_CP_URL = (
    "https://raw.githubusercontent.com/google/material-design-icons/master/variablefont/"
    "MaterialSymbolsRounded%5BFILL%2CGRAD%2Copsz%2Cwght%5D.codepoints"
)

NUMERAL_CHARS = "0123456789:%.- "
EXTRA_CJK = (
    "°·•—…×±←→↑↓%+"
    "，。：；！？、（）【】《》“”‘’"
    "日一二三四五六七八九十百千万秒分时年月日周"
    "录音机库降噪麦设置电量存储通知全部清除休眠关机重启高级"
    "响铃震动静音灯效省电音量蓝牙网络显示主题电池保护硬件自检系统更新"
    "智能追踪单人定向会议模式现场原声户外防风音乐已暂停剩余准备按开始保存删除取消确认"
    "充电中使用电池未充电已充满平滑充电上限保护标准充电"
    "无线待机传输中配对广播演讲翻页模式原声直通实时"
    "正在关机重启进入槽位切换备用分区扫描附近隐藏开放"
    "鼠尾草绿默认紫蓝纯黑亮度声卡测试音回放峰值马达内存温度内核"
    "暂无新文件标记播放停止"
    "文件传输仅充电免驱演示输入密码连接已保存已连接可见可被发现点击切换"
    "数据接口安全电脑读取设备体验退格空格大小写数字字母符号"
    "调稳索断恢复返回刷机引导调试就绪断开状态索引保持"
)

# Exact mapping: PUA codepoint -> official Google Material Symbols Rounded glyph name
MATERIAL_SYMBOL_MAP: list[tuple[int, str]] = [
    (0xE100, "wifi"),
    (0xE101, "bluetooth"),
    (0xE102, "lightbulb"),              # 灯效 (authentic Material lightbulb!)
    (0xE103, "vibration"),
    (0xE104, "notifications_active"),   # 响铃
    (0xE105, "notifications_off"),      # 静音
    (0xE106, "battery_saver"),
    (0xE107, "settings"),
    (0xE108, "light_mode"),
    (0xE109, "volume_up"),
    (0xE10A, "mic"),
    (0xE10B, "graphic_eq"),
    (0xE10C, "headset_mic"),
    (0xE10D, "bedtime"),
    (0xE10E, "power_settings_new"),
    (0xE10F, "restart_alt"),
    (0xE110, "tune"),
    (0xE111, "bolt"),
    (0xE112, "remove"),
    (0xE113, "add"),
    (0xE114, "play_arrow"),
    (0xE115, "stop"),
    (0xE116, "delete"),
    (0xE117, "arrow_back"),
    (0xE118, "chevron_right"),
    (0xE119, "check"),
    (0xE11A, "palette"),
    (0xE11B, "shield"),
    (0xE11C, "check_circle"),
    (0xE11D, "system_update"),
    (0xE11E, "notifications"),
    (0xE11F, "sd_storage"),
    (0xE120, "present_to_all"),
    (0xE121, "usb"),
    (0xE122, "folder"),
    (0xE123, "pause"),
    (0xE124, "bookmark"),
    (0xE125, "battery_5_bar"),
    (0xE126, "lock"),
    (0xE127, "backspace"),
    (0xE128, "bluetooth_searching"),
    (0xE129, "refresh"),
]


def ensure_material_symbols_font() -> tuple[str, dict[str, int]]:
    """Ensure official Google MaterialSymbolsRounded static instance (FILL=1, wght=500, opsz=24) & codepoints exist."""
    os.makedirs(MAT_CACHE_DIR, exist_ok=True)
    if not os.path.exists(MAT_VAR_TTF) or os.path.getsize(MAT_VAR_TTF) < 1_000_000:
        print(f"Downloading official MaterialSymbolsRounded TTF -> {MAT_VAR_TTF}")
        urllib.request.urlretrieve(MAT_TTF_URL, MAT_VAR_TTF)
    if not os.path.exists(MAT_CODEPOINTS) or os.path.getsize(MAT_CODEPOINTS) < 10_000:
        print(f"Downloading official MaterialSymbolsRounded codepoints -> {MAT_CODEPOINTS}")
        urllib.request.urlretrieve(MAT_CP_URL, MAT_CODEPOINTS)

    if not os.path.exists(MAT_STATIC_TTF):
        from fontTools.ttLib import TTFont
        from fontTools.varLib import instancer

        tt = TTFont(MAT_VAR_TTF)
        inst = instancer.instantiateVariableFont(tt, {"FILL": 1, "GRAD": 0, "opsz": 24, "wght": 500})
        inst.save(MAT_STATIC_TTF)
        print(f"Instantiated static MaterialSymbolsRounded TTF -> {MAT_STATIC_TTF}")

    cp_map: dict[str, int] = {}
    with open(MAT_CODEPOINTS, "r", encoding="utf-8") as f:
        for line in f:
            parts = line.strip().split()
            if len(parts) == 2:
                cp_map[parts[0]] = int(parts[1], 16)
    return MAT_STATIC_TTF, cp_map


def extract_outfit_ttfs() -> tuple[str | None, str | None]:
    """Extract Outfit Bold (700) & Medium (550) static TTFs from v51_lane1.html (or reuse cached)."""
    os.makedirs(ASSETS_DIR, exist_ok=True)
    bold_path = os.path.join(ASSETS_DIR, "Outfit-Bold.ttf")
    med_path = os.path.join(ASSETS_DIR, "Outfit-Medium.ttf")
    if os.path.exists(bold_path) and os.path.exists(med_path):
        return bold_path, med_path

    if not os.path.exists(LANE1_HTML):
        return None, None
    try:
        from fontTools.ttLib import TTFont
        from fontTools.varLib import instancer

        html = open(LANE1_HTML, "r", encoding="utf-8").read()
        m = re.search(r"data:font/woff2;base64,([A-Za-z0-9+/=]+)", html)
        if not m:
            return None, None
        woff2_bytes = base64.b64decode(m.group(1))

        for out_path, wght in ((bold_path, 700), (med_path, 550)):
            tt = TTFont(io.BytesIO(woff2_bytes))
            inst = instancer.instantiateVariableFont(tt, {"wght": wght})
            inst.flavor = None
            inst.save(out_path)
        print(f"Extracted Outfit TTFs: {bold_path}, {med_path}")
        return bold_path, med_path
    except Exception as exc:
        print(f"Warning: could not extract Outfit WOFF2 ({exc}), falling back to CJK bold.")
        return None, None


def find_cjk_font(weight: str) -> tuple[str, int]:
    """Return (path, ttc_index) for Source Han Sans SC (preferred) or Microsoft YaHei."""
    shs_candidates = sorted(glob.glob("/nix/store/*source-han-sans*/share/fonts/truetype/SourceHanSans.ttc"))
    if shs_candidates:
        shs = shs_candidates[0]
        target = {"regular": "Regular", "medium": "Medium", "bold": "Bold"}[weight]
        for idx in range(0, 45):
            try:
                f = ImageFont.truetype(shs, 16, index=idx)
                fam, sty = f.getname()
                if fam == "Source Han Sans SC" and sty == target:
                    return shs, idx
            except Exception:
                break
    msyh = "/mnt/c/Windows/Fonts/msyhbd.ttc" if weight == "bold" else "/mnt/c/Windows/Fonts/msyh.ttc"
    if os.path.exists(msyh):
        return msyh, 0
    raise FileNotFoundError("No Source Han Sans SC or msyh CJK font found")


def collect_cjk_codepoints() -> tuple[list[int], list[int]]:
    ascii_cps = list(range(0x20, 0x7F))
    extra: set[int] = set()
    for ch in EXTRA_CJK:
        if ord(ch) >= 0x80:
            extra.add(ord(ch))

    scan_globs = [
        os.path.join(UI_DIR, "include", "*.h"),
        os.path.join(UI_DIR, "libm3", "*.c"),
        os.path.join(UI_DIR, "systemui", "*.c"),
        os.path.join(UI_DIR, "systemui", "*.h"),
        os.path.join(UI_DIR, "apps", "*", "*.c"),
        os.path.join(UI_DIR, "apps", "*", "*.json"),
    ]
    for pattern in scan_globs:
        for path in sorted(glob.glob(pattern)):
            if os.path.basename(path) == "font_cjk.c":
                continue
            with open(path, "r", encoding="utf-8") as f:
                text = f.read()
            for ch in text:
                cp = ord(ch)
                if cp >= 0x80 and not (0xE000 <= cp <= 0xF8FF):
                    extra.add(cp)
    return ascii_cps, sorted(extra)


def split_sparse_buckets(cps: list[int]) -> list[list[int]]:
    if not cps:
        return []
    buckets: list[list[int]] = []
    cur = [cps[0]]
    for cp in cps[1:]:
        if (cur[0] < 0xE000 and cp > 0xF8FF) or (cp - cur[0] > 60000):
            buckets.append(cur)
            cur = [cp]
        else:
            cur.append(cp)
    buckets.append(cur)
    return buckets


def pack_4bpp(pixels: bytes) -> bytes:
    packed = bytearray()
    n = len(pixels)
    for i in range(0, n, 2):
        hi = (pixels[i] * 15 + 127) // 255
        lo = ((pixels[i + 1] * 15 + 127) // 255) if (i + 1 < n) else 0
        packed.append((hi << 4) | lo)
    return bytes(packed)


def rasterize_ttf_glyph(font: ImageFont.FreeTypeFont, cp: int) -> tuple[int, int, int, int, int, bytes]:
    ch = chr(cp)
    adv_px = font.getlength(ch)
    adv_w = max(1, min(4095, int(round(adv_px * 16.0))))
    bbox = font.getbbox(ch, anchor="ls")
    if bbox is None:
        return adv_w, 0, 0, 0, 0, b""
    left, top, right, bottom = bbox
    box_w = max(0, right - left)
    box_h = max(0, bottom - top)
    if box_w == 0 or box_h == 0:
        return adv_w, 0, 0, 0, 0, b""
    img = Image.new("L", (box_w, box_h), 0)
    draw = ImageDraw.Draw(img)
    draw.text((-left, -top), ch, font=font, fill=255, anchor="ls")
    ofs_x = max(-128, min(127, left))
    ofs_y = max(-128, min(127, -bottom))
    return adv_w, box_w, box_h, ofs_x, ofs_y, pack_4bpp(img.tobytes())


def render_material_symbol(font: ImageFont.FreeTypeFont, glyph_cp: int, px_size: int, ss: int) -> Image.Image:
    """Render an authentic Google Material Symbols Rounded glyph at ss*px_size and downsample with LANCZOS."""
    S = px_size * ss
    ch = chr(glyph_cp)
    img = Image.new("L", (S, S), 0)
    d = ImageDraw.Draw(img)

    # Render using Pillow's exact em-square centering so optical padding matches Google's 24dp grid
    bbox = font.getbbox(ch)
    if bbox:
        l, t, r, b = bbox
        gw = r - l
        gh = b - t
        # Keep official optical scale while centering cleanly in the SxS cell
        ox = (S - gw) / 2.0 - l
        oy = (S - gh) / 2.0 - t
        d.text((ox, oy), ch, font=font, fill=255)
    return img.resize((px_size, px_size), Image.Resampling.LANCZOS)


def emit_font_block(name: str, line_height: int, base_line: int,
                    glyph_entries: list[tuple[int, int, int, int, int, int, bytes]],
                    cmaps: list[dict], fallback: str | None) -> str:
    bitmap_data = bytearray()
    glyph_dscs = [(0, 0, 0, 0, 0, 0)]  # gid 0 reserved
    for _, adv_w, bw, bh, ox, oy, packed in glyph_entries:
        bidx = len(bitmap_data)
        bitmap_data.extend(packed)
        glyph_dscs.append((bidx, adv_w, bw, bh, ox, oy))

    lines: list[str] = []
    lines.append(f"/* === {name} ({len(glyph_entries)} glyphs, {len(bitmap_data)} bytes) === */")
    lines.append(f"static LV_ATTRIBUTE_LARGE_CONST const uint8_t {name}_bitmap[] = {{")
    for i in range(0, len(bitmap_data), 16):
        chunk = bitmap_data[i:i + 16]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")
    if not bitmap_data:
        lines.append("    0x00,")
    lines.append("};\n")

    lines.append(f"static const lv_font_fmt_txt_glyph_dsc_t {name}_glyph_dsc[] = {{")
    for idx, (bidx, adv_w, bw, bh, ox, oy) in enumerate(glyph_dscs):
        lines.append(
            f"    {{.bitmap_index = {bidx}, .adv_w = {adv_w}, .box_w = {bw}, "
            f".box_h = {bh}, .ofs_x = {ox}, .ofs_y = {oy}}}, /* gid {idx} */"
        )
    lines.append("};\n")

    for bi, cm in enumerate(cmaps):
        if cm.get("unicode_list"):
            lines.append(f"static const uint16_t {name}_ulist_{bi}[] = {{")
            ul = cm["unicode_list"]
            for i in range(0, len(ul), 12):
                lines.append("    " + ", ".join(f"0x{v:04x}" for v in ul[i:i + 12]) + ",")
            lines.append("};\n")

    lines.append(f"static const lv_font_fmt_txt_cmap_t {name}_cmaps[] = {{")
    for bi, cm in enumerate(cmaps):
        ul_sym = f"{name}_ulist_{bi}" if cm.get("unicode_list") else "NULL"
        ul_len = len(cm["unicode_list"]) if cm.get("unicode_list") else 0
        lines.append("    {")
        lines.append(f"        .range_start = 0x{cm['range_start']:04x}, .range_length = {cm['range_length']}, .glyph_id_start = {cm['gid_start']},")
        lines.append(f"        .unicode_list = {ul_sym}, .glyph_id_ofs_list = NULL, .list_length = {ul_len},")
        lines.append(f"        .type = {cm['type']}")
        lines.append("    },")
    lines.append("};\n")

    lines.append(f"static const lv_font_fmt_txt_dsc_t {name}_dsc = {{")
    lines.append(f"    .glyph_bitmap = {name}_bitmap,")
    lines.append(f"    .glyph_dsc = {name}_glyph_dsc,")
    lines.append(f"    .cmaps = {name}_cmaps,")
    lines.append("    .kern_dsc = NULL, .kern_scale = 0,")
    lines.append(f"    .cmap_num = {len(cmaps)}, .bpp = 4, .kern_classes = 0, .bitmap_format = 0,")
    lines.append("};\n")

    fb_expr = f"&{fallback}" if fallback else "NULL"
    lines.append(f"const lv_font_t {name} = {{")
    lines.append("    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,")
    lines.append("    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,")
    lines.append("    .release_glyph = NULL,")
    lines.append(f"    .line_height = {line_height}, .base_line = {base_line},")
    lines.append("    .subpx = LV_FONT_SUBPX_NONE, .underline_position = -1, .underline_thickness = 1,")
    lines.append(f"    .dsc = &{name}_dsc, .fallback = {fb_expr}, .user_data = NULL,")
    lines.append("};\n")
    return "\n".join(lines)


def build_cjk_font(name: str, px_size: int, weight: str, ascii_cps: list[int],
                   sparse_buckets: list[list[int]], fallback: str | None) -> str:
    fpath, fidx = find_cjk_font(weight)
    font = ImageFont.truetype(fpath, px_size, index=fidx)
    entries = []
    max_above, max_below = px_size, 3
    for cp in ascii_cps:
        adv_w, bw, bh, ox, oy, pk = rasterize_ttf_glyph(font, cp)
        entries.append((cp, adv_w, bw, bh, ox, oy, pk))
        if bh > 0:
            max_above = max(max_above, bh + oy)
            max_below = max(max_below, -oy)
    for b in sparse_buckets:
        for cp in b:
            adv_w, bw, bh, ox, oy, pk = rasterize_ttf_glyph(font, cp)
            entries.append((cp, adv_w, bw, bh, ox, oy, pk))
            if bh > 0:
                max_above = max(max_above, bh + oy)
                max_below = max(max_below, -oy)

    cmaps = [{
        "range_start": ascii_cps[0], "range_length": len(ascii_cps),
        "gid_start": 1, "unicode_list": None,
        "type": "LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY",
    }]
    gid = 1 + len(ascii_cps)
    for b in sparse_buckets:
        s = b[0]
        cmaps.append({
            "range_start": s, "range_length": b[-1] - s + 1,
            "gid_start": gid, "unicode_list": [cp - s for cp in b],
            "type": "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY",
        })
        gid += len(b)
    return emit_font_block(name, max_above + max_below, max_below, entries, cmaps, fallback)


def build_numeral_font(name: str, px_size: int, ttf_path: str | None, fallback_weight: str) -> str:
    fpath, fidx = find_cjk_font(fallback_weight)
    fb_font = ImageFont.truetype(fpath, px_size, index=fidx)
    primary_cmap: set[int] = set()
    if ttf_path and os.path.exists(ttf_path):
        font = ImageFont.truetype(ttf_path, px_size)
        try:
            from fontTools.ttLib import TTFont
            primary_cmap = set(TTFont(ttf_path).getBestCmap().keys())
        except Exception:
            primary_cmap = set(range(ord("0"), ord("9") + 1)) | {ord(":"), ord(" ")}
    else:
        font = fb_font

    cps = sorted(set(ord(c) for c in NUMERAL_CHARS))
    entries = []
    max_above, max_below = int(px_size * 0.78), 2
    for cp in cps:
        use_font = font if (not primary_cmap or cp in primary_cmap) else fb_font
        adv_w, bw, bh, ox, oy, pk = rasterize_ttf_glyph(use_font, cp)
        entries.append((cp, adv_w, bw, bh, ox, oy, pk))
        if bh > 0:
            max_above = max(max_above, bh + oy)
            max_below = max(max_below, -oy)

    s = cps[0]
    cmaps = [{
        "range_start": s, "range_length": cps[-1] - s + 1,
        "gid_start": 1, "unicode_list": [cp - s for cp in cps],
        "type": "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY",
    }]
    return emit_font_block(name, max_above + max_below, max_below, entries, cmaps, None)


def build_icon_font(name: str, px_size: int, mat_ttf: str, cp_map: dict[str, int]) -> str:
    ss = 8
    font = ImageFont.truetype(mat_ttf, px_size * ss)
    entries = []
    for pua_cp, sym_name in MATERIAL_SYMBOL_MAP:
        if sym_name not in cp_map:
            raise KeyError(f"Material Symbol '{sym_name}' not found in codepoints")
        img = render_material_symbol(font, cp_map[sym_name], px_size, ss)
        adv_w = px_size * 16
        entries.append((pua_cp, adv_w, px_size, px_size, 0, 0, pack_4bpp(img.tobytes())))
    cmaps = [{
        "range_start": MATERIAL_SYMBOL_MAP[0][0],
        "range_length": len(MATERIAL_SYMBOL_MAP),
        "gid_start": 1,
        "unicode_list": None,
        "type": "LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY",
    }]
    return emit_font_block(name, px_size, 0, entries, cmaps, None)


def verify_cjk_coverage(extra_cps: list[int]) -> None:
    """Verify every collected non-ASCII codepoint exists in Source Han Sans SC / fallback font."""
    from fontTools.ttLib import TTFont

    missing_total: dict[str, list[int]] = {}
    for weight in ("regular", "medium", "bold"):
        fpath, fidx = find_cjk_font(weight)
        tt = TTFont(fpath, fontNumber=fidx)
        cmap = tt.getBestCmap() or {}
        missing = [cp for cp in extra_cps if cp not in cmap]
        if missing:
            missing_total[weight] = missing
    if missing_total:
        for w, cps in missing_total.items():
            chars = "".join(chr(c) for c in cps)
            print(f"ERROR: Missing CJK glyphs in weight '{w}': {len(cps)} ({chars})", file=sys.stderr)
        raise SystemExit(1)
    print(f"Verified CJK glyph coverage across regular/medium/bold: {len(extra_cps)} codepoints, 0 missing.")


def main() -> int:
    os.makedirs(OUT_DIR, exist_ok=True)
    mat_ttf, cp_map = ensure_material_symbols_font()
    outfit_bold, outfit_med = extract_outfit_ttfs()
    ascii_cps, extra_cps = collect_cjk_codepoints()
    verify_cjk_coverage(extra_cps)
    sparse_buckets = split_sparse_buckets(extra_cps)
    print(
        f"Collected {len(ascii_cps)} ASCII + {len(extra_cps)} CJK codepoints + "
        f"{len(MATERIAL_SYMBOL_MAP)} official Google Material Symbols Rounded icons."
    )

    h_path = os.path.join(OUT_DIR, "font_cjk.h")
    c_path = os.path.join(OUT_DIR, "font_cjk.c")

    font_syms = [
        "font_cjk_12", "font_cjk_14", "font_cjk_15", "font_cjk_16",
        "font_cjk_17", "font_cjk_18", "font_cjk_20", "font_cjk_22",
        "font_num_28", "font_num_36", "font_num_42", "font_num_50", "font_num_116",
        "font_icon_16", "font_icon_20", "font_icon_22",
        "font_icon_26", "font_icon_28", "font_icon_38",
    ]
    with open(h_path, "w", encoding="utf-8") as hf:
        hf.write("#ifndef FONT_CJK_H\n#define FONT_CJK_H\n#include \"lvgl.h\"\n\n")
        for sym in font_syms:
            hf.write(f"LV_FONT_DECLARE({sym});\n")
        hf.write("\n#endif /* FONT_CJK_H */\n")

    sections = [
        "/* Auto-generated by packages/ui/gen_cjk_fonts.py — 4-bpp Wear OS 6 fonts & official Material Symbols Rounded icons. */",
        '#include "font_cjk.h"\n',
        build_cjk_font("font_cjk_12", 12, "regular", ascii_cps, sparse_buckets, "lv_font_montserrat_12"),
        build_cjk_font("font_cjk_14", 14, "medium",  ascii_cps, sparse_buckets, "lv_font_montserrat_14"),
        build_cjk_font("font_cjk_15", 15, "medium",  ascii_cps, sparse_buckets, "lv_font_montserrat_14"),
        build_cjk_font("font_cjk_16", 16, "bold",    ascii_cps, sparse_buckets, "lv_font_montserrat_16"),
        build_cjk_font("font_cjk_17", 17, "bold",    ascii_cps, sparse_buckets, "lv_font_montserrat_16"),
        build_cjk_font("font_cjk_18", 18, "bold",    ascii_cps, sparse_buckets, "lv_font_montserrat_20"),
        build_cjk_font("font_cjk_20", 20, "bold",    ascii_cps, sparse_buckets, "lv_font_montserrat_20"),
        build_cjk_font("font_cjk_22", 22, "bold",    ascii_cps, sparse_buckets, "lv_font_montserrat_20"),
        build_numeral_font("font_num_28",  31, outfit_bold, "bold"),
        build_numeral_font("font_num_36",  40, outfit_med,  "medium"),
        build_numeral_font("font_num_42",  44, outfit_med,  "medium"),
        build_numeral_font("font_num_50",  52, outfit_med,  "medium"),
        build_numeral_font("font_num_116", 124, outfit_bold, "bold"),
        build_icon_font("font_icon_16", 16, mat_ttf, cp_map),
        build_icon_font("font_icon_20", 20, mat_ttf, cp_map),
        build_icon_font("font_icon_22", 22, mat_ttf, cp_map),
        build_icon_font("font_icon_26", 26, mat_ttf, cp_map),
        build_icon_font("font_icon_28", 28, mat_ttf, cp_map),
        build_icon_font("font_icon_38", 38, mat_ttf, cp_map),
    ]

    with open(c_path, "w", encoding="utf-8") as cf:
        cf.write("\n".join(sections))

    print(f"Wrote {h_path} ({os.path.getsize(h_path)} bytes)")
    print(f"Wrote {c_path} ({os.path.getsize(c_path)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
