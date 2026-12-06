#!/usr/bin/env python3
"""Convert LVGL 4bpp font C sources into JetWatch's own mask format.

The new UI engine (src/gfx) draws text straight from 4bpp alpha masks, the
same layout LVGL uses for its bitmaps: two pixels per byte, left pixel in the
high nibble, row stride = (w + 1) / 2.  We only extract the glyphs, the
unicode map and per-row extents (first/last inked column), so the runtime does
not depend on LVGL at all.

Usage:  python3 tools/jetfont.py
Writes: src/gfx/jet_font_mont_12.cpp ... and src/gfx/jet_fonts.h
"""
import os
import re
import sys

SRC = os.path.join(os.path.dirname(__file__), "..", "src")
OUT = os.path.join(SRC, "gfx")

FONTS = [
    ("font_mont_12", "jet_font_12", 12),
    ("font_mont_16", "jet_font_16", 16),
    ("font_mont_24", "jet_font_24", 24),
    ("font_mont_40", "jet_font_40", 40),
    ("font_mont_60", "jet_font_60", 60),
]


def strip_comments(s):
    return re.sub(r"/\*.*?\*/", "", s, flags=re.S)


def parse_array(text, name):
    m = re.search(re.escape(name) + r"\s*\[\s*\]\s*=\s*\{(.*?)\n\};", text, re.S)
    if not m:
        raise SystemExit("array %s not found" % name)
    body = strip_comments(m.group(1))
    return [int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{1,2})", body)]


def parse(path):
    text = open(path, encoding="utf-8").read()
    bpp = int(re.search(r"\.bpp\s*=\s*(\d+)", text).group(1))
    if bpp != 4:
        raise SystemExit("%s: only 4bpp fonts are supported (got %d)" % (path, bpp))

    line_height = int(re.search(r"\.line_height\s*=\s*(\d+)", text).group(1))
    base_line = int(re.search(r"\.base_line\s*=\s*(\d+)", text).group(1))
    ascent = line_height - base_line

    bitmap = parse_array(text, "glyph_bitmap")

    dsc_text = re.search(r"glyph_dsc\s*\[\s*\]\s*=\s*\{(.*?)\n\};", text, re.S).group(1)
    dsc_text = strip_comments(dsc_text)
    glyphs = []
    for m in re.finditer(
        r"\{\s*\.bitmap_index\s*=\s*(\d+),\s*\.adv_w\s*=\s*(\d+),\s*\.box_w\s*=\s*(\d+),"
        r"\s*\.box_h\s*=\s*(\d+),\s*\.ofs_x\s*=\s*(-?\d+),\s*\.ofs_y\s*=\s*(-?\d+)\s*\}",
        dsc_text,
    ):
        glyphs.append(tuple(int(x) for x in m.groups()))

    # unicode lists used by sparse cmaps
    lists = {}
    for m in re.finditer(r"unicode_list_(\w+)\s*\[\s*\]\s*=\s*\{(.*?)\n\};", text, re.S):
        lists["unicode_list_" + m.group(1)] = [
            int(x, 0) for x in re.findall(r"0x[0-9a-fA-F]+|\d+", strip_comments(m.group(2)))
        ]

    cmap_text = re.search(r"cmaps\s*\[\s*\]\s*=\s*\{(.*?)\n\};", text, re.S).group(1)
    map_code = {}
    for m in re.finditer(
        r"\.range_start\s*=\s*(\d+),\s*\.range_length\s*=\s*(\d+),\s*\.glyph_id_start\s*=\s*(\d+),"
        r"\s*\.unicode_list\s*=\s*([A-Za-z0-9_]+|NULL),\s*\.glyph_id_ofs_list\s*=\s*([A-Za-z0-9_]+|NULL),"
        r"\s*\.list_length\s*=\s*(\d+),\s*\.type\s*=\s*([A-Z0-9_]+)",
        strip_comments(cmap_text),
    ):
        start, length, gid0 = int(m.group(1)), int(m.group(2)), int(m.group(3))
        ulist, ofslist, list_len, ctype = m.group(4), m.group(5), int(m.group(6)), m.group(7)
        if ctype == "LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY":
            for i in range(length):
                map_code[start + i] = gid0 + i
        elif ctype == "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY":
            ul = lists.get(ulist, [])
            for i in range(min(list_len, len(ul))):
                map_code[start + ul[i]] = gid0 + i
        else:
            raise SystemExit("%s: unsupported cmap type %s" % (path, ctype))

    out = []
    for code, gid in map_code.items():
        if gid <= 0 or gid >= len(glyphs):
            continue
        bidx, adv_w, w, h, ofs_x, ofs_y = glyphs[gid]
        # LVGL was generated with --stride 1: pixels are packed continuously
        # (no per-row padding), so a row of odd width can start in the low
        # nibble.  Unpack and re-pack with our own byte-aligned rows.
        n = (w * h + 1) // 2
        raw = bitmap[bidx:bidx + n]
        if len(raw) != n:
            raise SystemExit("%s: glyph U+%04X out of range" % (path, code))
        stride = (w + 1) // 2
        data = bytearray(stride * h)
        for k in range(w * h):
            v = (raw[k >> 1] >> 4) if not (k & 1) else (raw[k >> 1] & 0xF)
            data[(k // w) * stride + (k % w) // 2] |= v << (4 if not ((k % w) & 1) else 0)
        data = bytes(data)
        ext = []
        for r in range(h):
            row = data[r * stride:(r + 1) * stride]
            first, last = 255, 0
            for i in range(w):
                v = (row[i >> 1] >> (4 if not (i & 1) else 0)) & 0xF
                if v:
                    if first == 255:
                        first = i
                    last = i
            if first == 255:
                ext.append((255, 0))
            else:
                ext.append((first, last))
        adv = (adv_w + 8) >> 4
        oy = ascent - h - ofs_y
        out.append((code, w, h, adv, ofs_x, oy, data, ext))

    out.sort(key=lambda g: g[0])
    return ascent, line_height, out


HEADER = """// Generated by tools/jetfont.py — do not edit.
#pragma once
#include "jet_font.h"

extern const JetFont jet_font_12;
extern const JetFont jet_font_16;
extern const JetFont jet_font_24;
extern const JetFont jet_font_40;
extern const JetFont jet_font_60;
"""


def emit(prefix, size, ascent, line, glyphs):
    lines = []
    add = lines.append
    add("// Generated by tools/jetfont.py — do not edit.")
    add('#include "jet_fonts.h"')
    add("")
    add("static const uint8_t %s_bits[] = {" % prefix)
    for _, _, _, _, _, _, data, _ in glyphs:
        rows = [",".join("0x%02x" % b for b in data[i:i + 32]) for i in range(0, len(data), 32)]
        for r in rows:
            add("  " + r + ",")
    add("};")
    add("")
    add("static const uint8_t %s_ext[] = {" % prefix)
    ext_all = []
    for _, _, _, _, _, _, _, ext in glyphs:
        for a, b in ext:
            ext_all.extend((a, b))
    for i in range(0, len(ext_all), 32):
        add("  " + ",".join(str(v) for v in ext_all[i:i + 32]) + ",")
    add("};")
    add("")
    # Byte offsets of each glyph in the two blobs
    mask_lines = []
    off = 0
    eoff = 0
    for code, w, h, adv, ox, oy, data, ext in glyphs:
        mask_lines.append(
            "  {%d,%d,%d,%d,%d, %s_bits+%d, %s_ext+%d}, // U+%04X"
            % (w, h, ox, oy, adv, prefix, off, prefix, eoff, code)
        )
        off += len(data)
        eoff += 2 * h
    add("static const JetMask %s_masks[] = {" % prefix)
    lines.extend(mask_lines)
    add("};")
    add("")
    add("static const JetGlyph %s_glyphs[] = {" % prefix)
    i = 0
    for code, *_ in glyphs:
        add("  {0x%04X, &%s_masks[%d]}," % (code, prefix, i))
        i += 1
    add("};")
    add("")
    add("const JetFont %s = {%d, %d, %d, %d, %s_glyphs};" % (prefix, size, line, ascent, len(glyphs), prefix))
    add("")
    return "\n".join(lines)


def main():
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, "jet_fonts.h"), "w", encoding="utf-8") as f:
        f.write(HEADER)
    for src_name, prefix, size in FONTS:
        path = os.path.join(SRC, "font", src_name + ".c")
        ascent, line, glyphs = parse(path)
        code = emit(prefix, size, ascent, line, glyphs)
        dst = os.path.join(OUT, prefix + ".cpp")
        open(dst, "w", encoding="utf-8").write(code)
        nbytes = sum(len(g[6]) for g in glyphs)
        print("%-14s %3d glyphs, %6d bytes bitmap, %6d lines -> %s"
              % (src_name, len(glyphs), nbytes, code.count("\n"), os.path.relpath(dst)))


if __name__ == "__main__":
    main()
