#!/usr/bin/env python3
"""
Bake pre-rendered 8-bit anti-aliased UI fonts (Regular, Bold, Code Mono)
from installed Windows fonts using GDI GetGlyphOutlineW (GGO_GRAY8_BITMAP).
Zero third-party Python dependencies.
"""

import argparse
import ctypes
from ctypes import wintypes
import os
import struct
import sys

MAGIC = 0x31464155  # "UAF1" little-endian
VERSION = 1

GGO_METRICS = 0
GGO_GRAY8_BITMAP = 6
GGI_MARK_NONEXISTING_GLYPHS = 0x0001
CLEARTYPE_QUALITY = 5
ANTIALIASED_QUALITY = 4
DEFAULT_CHARSET = 1
OUT_TT_PRECIS = 4
CLIP_DEFAULT_PRECIS = 0
FF_DONTCARE = 0
FW_NORMAL = 400
FW_SEMIBOLD = 600
FW_BOLD = 700

gdi32 = ctypes.windll.gdi32
user32 = ctypes.windll.user32


class FIXED(ctypes.Structure):
    _fields_ = [("fract", wintypes.WORD), ("value", ctypes.c_short)]


class MAT2(ctypes.Structure):
    _fields_ = [("eM11", FIXED), ("eM12", FIXED), ("eM21", FIXED), ("eM22", FIXED)]


class POINT(ctypes.Structure):
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]


class GLYPHMETRICS(ctypes.Structure):
    _fields_ = [
        ("gmBlackBoxX", wintypes.UINT),
        ("gmBlackBoxY", wintypes.UINT),
        ("gmptGlyphOrigin", POINT),
        ("gmCellIncX", ctypes.c_short),
        ("gmCellIncY", ctypes.c_short),
    ]


class TEXTMETRICW(ctypes.Structure):
    _fields_ = [
        ("tmHeight", ctypes.c_long),
        ("tmAscent", ctypes.c_long),
        ("tmDescent", ctypes.c_long),
        ("tmInternalLeading", ctypes.c_long),
        ("tmExternalLeading", ctypes.c_long),
        ("tmAveCharWidth", ctypes.c_long),
        ("tmMaxCharWidth", ctypes.c_long),
        ("tmWeight", ctypes.c_long),
        ("tmOverhang", ctypes.c_long),
        ("tmDigitizedAspectX", ctypes.c_long),
        ("tmDigitizedAspectY", ctypes.c_long),
        ("tmFirstChar", wintypes.WCHAR),
        ("tmLastChar", wintypes.WCHAR),
        ("tmDefaultChar", wintypes.WCHAR),
        ("tmBreakChar", wintypes.WCHAR),
        ("tmItalic", wintypes.BYTE),
        ("tmUnderlined", wintypes.BYTE),
        ("tmStruckOut", wintypes.BYTE),
        ("tmPitchAndFamily", wintypes.BYTE),
        ("tmCharSet", wintypes.BYTE),
    ]


IDENTITY_MAT2 = MAT2(
    FIXED(0, 1), FIXED(0, 0),
    FIXED(0, 0), FIXED(0, 1),
)


def gb2312_all_chars() -> list[int]:
    cps = []
    # Full GB2312 Hanzi: Level-1 (rows 16..55, 0xB0..0xD7) + Level-2 (rows 56..87, 0xD8..0xF7)
    for b1 in range(0xB0, 0xF8):
        for b2 in range(0xA1, 0xFF):
            if b1 == 0xD7 and b2 >= 0xFA:
                continue
            try:
                ch = bytes([b1, b2]).decode("gb2312")
                if len(ch) == 1:
                    cps.append(ord(ch))
            except UnicodeDecodeError:
                pass
    # CJK Symbols and Punctuation (U+3000..U+303F) & Halfwidth/Fullwidth (U+FF01..U+FF5E)
    for cp in range(0x3000, 0x3040):
        cps.append(cp)
    for cp in range(0xFF01, 0xFF5F):
        cps.append(cp)
    return cps


UI_SYMBOLS = (
    "\u00B7\u2022\u2013\u2014\u2010\u2011\u2212\u2026"
    "\u00D7\u2713\u2714\u2715\u2717\u26A0"
    "\u25B8\u25BE\u25B2\u25BC\u2190\u2192\u2191\u2193\u2194\u21B5\u21D2\u21D0"
    "\u25CF\u25CB\u25C6\u25A0\u2605\u2606"
    "\u00B1\u00F7\u2264\u2265\u2260\u2248\u00B0\u00B5\u03A9\u00A7\u00A9\u00AE\u2122"
    "\u2018\u2019\u201C\u201D\uFFE5"
    "\u2460\u2461\u2462\u2463\u2464\u2465\u2466\u2467\u2468\u2469"
)

UI_EXTRA_CHARS = (
    UI_SYMBOLS
    + "，。：；！？（）【】《》、～"
    + "系统遥测版本厂商内存设备网络已连接未链接断开就绪处理中等待取消确认拒绝批准执行"
    + "发送清空导出退出深色浅色主题模式输出视图原始美化只读保护可写高危原生工具"
    + "快捷指令对话诊断条数回到底部滚屏鼠标键盘抗锯齿字库物理磁盘分区目录文件字节"
    + "提示错误警告成功失败状态参数结果检查全部仅只与写显示安确认级别入映射寄存器端口"
)


def common_symbol_codepoints() -> list[int]:
    ranges = [
        (0x00A1, 0x0100),  # Latin-1 Supplement
        (0x0391, 0x03CA),  # Greek letters
        (0x2010, 0x2040),  # General Punctuation
        (0x2190, 0x2200),  # Arrows
        (0x2200, 0x2300),  # Mathematical Operators
        (0x2460, 0x2474),  # Enclosed Alphanumerics
        (0x2500, 0x2580),  # Box Drawing
        (0x2580, 0x25A0),  # Block Elements
        (0x25A0, 0x2600),  # Geometric Shapes
        (0x2600, 0x2700),  # Misc Symbols
        (0x2700, 0x27C0),  # Dingbats
    ]
    cps = []
    for lo, hi in ranges:
        cps.extend(range(lo, hi))
    return cps


def collect_codepoints(include_gb2312: bool, extra_text: str) -> list[int]:
    cps = set(range(0x20, 0x7F))
    cps.update(common_symbol_codepoints())
    for ch in extra_text:
        cps.add(ord(ch))
    if include_gb2312:
        cps.update(gb2312_all_chars())
    return sorted(cps)


def create_single_font(name: str, pixel_height: int, weight: int):
    return gdi32.CreateFontW(
        -pixel_height,
        0,
        0,
        0,
        weight,
        0,
        0,
        0,
        DEFAULT_CHARSET,
        OUT_TT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY,
        FF_DONTCARE,
        name,
    )


def create_best_font(names: list[str], pixel_height: int, weight: int):
    hdc = user32.GetDC(None)
    chosen = None
    chosen_name = names[-1]
    try:
        for name in names:
            hfont = create_single_font(name, pixel_height, weight)
            if not hfont:
                continue
            if hdc:
                old = gdi32.SelectObject(hdc, hfont)
                buf = ctypes.create_unicode_buffer(64)
                gdi32.GetTextFaceW(hdc, 64, buf)
                gdi32.SelectObject(hdc, old)
                actual = buf.value.lower()
                want = name.lower()
                if want == actual or want in actual or actual in want:
                    chosen = hfont
                    chosen_name = buf.value
                    break
                gdi32.DeleteObject(hfont)
            else:
                chosen = hfont
                chosen_name = name
                break
        if chosen is None:
            for name in names:
                hfont = create_single_font(name, pixel_height, weight)
                if hfont:
                    chosen = hfont
                    chosen_name = name
                    break
    finally:
        if hdc:
            user32.ReleaseDC(None, hdc)
    if chosen is None:
        raise RuntimeError(f"Failed to create font from {names}")
    return chosen, chosen_name


def font_has_glyph(hdc, cp: int) -> bool:
    gi = wintypes.WORD(0xFFFF)
    buf = ctypes.create_unicode_buffer(chr(cp))
    rc = gdi32.GetGlyphIndicesW(hdc, buf, 1, ctypes.byref(gi), GGI_MARK_NONEXISTING_GLYPHS)
    return rc == 1 and gi.value != 0xFFFF


def bake_face(font_names: list[str], pixel_height: int, weight: int, codepoints: list[int], fallback_names: list[str] | None = None):
    hdc = user32.GetDC(None)
    if not hdc:
        raise RuntimeError("GetDC(NULL) failed")
    hfont, chosen_name = create_best_font(font_names, pixel_height, weight)
    fallback_fonts = []
    for fname in (fallback_names or ["Segoe UI", "Consolas", "Segoe UI Symbol", "Noto Sans SC", "Microsoft YaHei UI", "SimSun"]):
        if fname != chosen_name:
            fh = create_single_font(fname, pixel_height, weight)
            if fh:
                fallback_fonts.append(fh)
    old_font = gdi32.SelectObject(hdc, hfont)

    try:
        tm = TEXTMETRICW()
        if not gdi32.GetTextMetricsW(hdc, ctypes.byref(tm)):
            raise RuntimeError("GetTextMetricsW failed")

        line_height = max(int(tm.tmHeight), pixel_height + 2)
        ascent = int(tm.tmAscent)
        glyphs = []
        fallback_hits = 0

        for cp in codepoints:
            gdi32.SelectObject(hdc, hfont)
            used_fallback = False
            if not font_has_glyph(hdc, cp):
                found = False
                for fh in fallback_fonts:
                    gdi32.SelectObject(hdc, fh)
                    if font_has_glyph(hdc, cp):
                        found = True
                        used_fallback = True
                        break
                if not found:
                    continue

            gm = GLYPHMETRICS()
            sz = gdi32.GetGlyphOutlineW(
                hdc, cp, GGO_GRAY8_BITMAP, ctypes.byref(gm), 0, None, ctypes.byref(IDENTITY_MAT2)
            )
            if sz == 0xFFFFFFFF:
                # Try metrics-only for fallback width
                sz_m = gdi32.GetGlyphOutlineW(
                    hdc, cp, GGO_METRICS, ctypes.byref(gm), 0, None, ctypes.byref(IDENTITY_MAT2)
                )
                if sz_m == 0xFFFFFFFF:
                    continue
                glyphs.append((cp, 0, 0, 0, 0, max(1, int(gm.gmCellIncX)), b""))
                if used_fallback:
                    fallback_hits += 1
                continue

            if sz == 0:
                glyphs.append((cp, 0, 0, 0, 0, max(1, int(gm.gmCellIncX)), b""))
                if used_fallback:
                    fallback_hits += 1
                continue

            raw_buf = (ctypes.c_ubyte * sz)()
            rc = gdi32.GetGlyphOutlineW(
                hdc, cp, GGO_GRAY8_BITMAP, ctypes.byref(gm), sz, raw_buf, ctypes.byref(IDENTITY_MAT2)
            )
            if rc == 0xFFFFFFFF:
                continue

            w = int(gm.gmBlackBoxX)
            h = int(gm.gmBlackBoxY)
            stride = (w + 3) & ~3
            alpha = bytearray(w * h)
            for row in range(h):
                row_off = row * stride
                dst_off = row * w
                for col in range(w):
                    v = raw_buf[row_off + col]
                    if v >= 64:
                        alpha[dst_off + col] = 255
                    elif v > 0:
                        alpha[dst_off + col] = (v * 255 + 32) // 64

            off_x = int(gm.gmptGlyphOrigin.x)
            off_y = ascent - int(gm.gmptGlyphOrigin.y)
            adv_x = max(1, int(gm.gmCellIncX))
            glyphs.append((cp, off_x, off_y, w, h, adv_x, bytes(alpha)))
            if used_fallback:
                fallback_hits += 1

        print(f"[Font] Baked '{chosen_name}' ({pixel_height}px, w={weight}): {len(glyphs)} glyphs ({fallback_hits} fallback), lh={line_height}, asc={ascent}")
        return {
            "line_height": line_height,
            "ascent": ascent,
            "glyphs": glyphs,
        }
    finally:
        gdi32.SelectObject(hdc, old_font)
        gdi32.DeleteObject(hfont)
        for fh in fallback_fonts:
            gdi32.DeleteObject(fh)
        user32.ReleaseDC(None, hdc)


def build_font_pack(output_path: str):
    full_cps = collect_codepoints(True, UI_EXTRA_CHARS)
    mono_cps = collect_codepoints(False, UI_SYMBOLS)
    face_specs = [
        (["Noto Sans SC", "DengXian", "Microsoft YaHei UI", "Segoe UI", "Arial"], 15, FW_NORMAL, full_cps),
        (["Noto Sans SC", "DengXian", "Microsoft YaHei UI", "Segoe UI", "Arial Bold"], 15, FW_SEMIBOLD, full_cps),
        (["Cascadia Mono", "Consolas", "Courier New"], 14, FW_NORMAL, mono_cps),
    ]

    faces = [bake_face(names, px, wt, cps) for (names, px, wt, cps) in face_specs]
    face_count = len(faces)
    total_glyphs = sum(len(f["glyphs"]) for f in faces)

    header_size = 16
    face_table_size = face_count * 12
    glyph_table_size = total_glyphs * 20
    bitmap_data_off = header_size + face_table_size + glyph_table_size

    header = struct.pack("<IHHII", MAGIC, VERSION, face_count, total_glyphs, bitmap_data_off)
    face_bytes = bytearray()
    glyph_bytes = bytearray()
    bitmap_bytes = bytearray()

    cur_glyph_idx = 0
    for f in faces:
        gcount = len(f["glyphs"])
        face_bytes.extend(struct.pack("<HHII", f["line_height"], f["ascent"], cur_glyph_idx, gcount))
        cur_glyph_idx += gcount
        for (cp, ox, oy, w, h, adv, bmp) in f["glyphs"]:
            bm_off = len(bitmap_bytes)
            bitmap_bytes.extend(bmp)
            glyph_bytes.extend(struct.pack("<IhhHHHHI", cp, ox, oy, w, h, adv, 0, bm_off))

    os.makedirs(os.path.dirname(os.path.abspath(output_path)), exist_ok=True)
    with open(output_path, "wb") as fp:
        fp.write(header)
        fp.write(face_bytes)
        fp.write(glyph_bytes)
        fp.write(bitmap_bytes)

    total_sz = os.path.getsize(output_path)
    print(f"[Font] Wrote {output_path} ({total_sz} bytes, {total_glyphs} total glyphs)")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("-o", "--output", required=True)
    args = parser.parse_args()
    build_font_pack(args.output)


if __name__ == "__main__":
    main()
