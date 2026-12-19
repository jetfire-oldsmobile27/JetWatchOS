#!/usr/bin/env python3
"""render2.py — contact sheets for the noise-meter and speedometer screens.
   python3 hostsim/render2.py noise  out.png [--cols N] [--scale S]
   python3 hostsim/render2.py speed  out.png [--cols N] [--scale S]
Each scene = (caption, [args for hostsim/sim_noise | sim_speed]). Edit SCENES to try other states."""
import subprocess, sys, os
from PIL import Image, ImageDraw
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import render as R
HERE = os.path.dirname(os.path.abspath(__file__))
# sim_noise args: t head L R peakL peakR min leq max flags      (flags: c=clip l/r=dead channel n=no data f=below floor, '-' = none)
NOISE = [
  ("тишина 34 дБА",            ["3.0", "34", "33", "35", "36", "38", "31", "33", "38", "-"]),
  ("разговор 58, L≈R",         ["3.0", "58", "56", "60", "62", "64", "36", "52", "68", "-"]),
  ("офис 66, L громче",        ["3.0", "66", "72", "58", "78", "64", "40", "58", "80", "-"]),
  ("улица 78",                 ["3.0", "78", "80", "75", "88", "82", "48", "69", "90", "-"]),
  ("громко 91 (янтарь)",       ["3.0", "91", "92", "89", "98", "95", "52", "78", "97", "-"]),
  ("опасно 104 + перегруз",    ["3.0", "104", "105", "101", "110", "108", "55", "88", "110", "c"]),
  ("нет данных",               ["0.2", "0", "30", "30", "30", "30", "0", "0", "0", "n"]),
  ("ниже порога <30",          ["3.0", "30", "30", "30", "31", "31", "30", "30", "31", "f"]),
  ("R молчит (один микрофон)", ["3.0", "60", "60", "30", "66", "30", "40", "55", "70", "r"]),
]
# sim_speed args: state t t_state speed scale sats_used sats_view hdop vmax dist search_s
SPEED = [
  ("поиск, запуск 0:03",       ["search", "1.4", "1.4", "0", "60", "0", "0", "99", "0", "0", "3"]),
  ("поиск, 3 спутника 0:21",   ["search", "6.2", "6.2", "0", "60", "3", "7", "99", "0", "0", "21"]),
  ("поиск >45 c: подсказка",   ["search", "20.0", "20.0", "0", "60", "2", "5", "99", "0", "0", "58"]),
  ("захват: волна 0.30 c",     ["track", "30.0", "0.30", "0", "60", "7", "11", "1.3", "0", "0", "0"]),
  ("захват: волна 0.75 c",     ["track", "30.0", "0.75", "0", "60", "7", "11", "1.3", "0", "0", "0"]),
  ("стоим 0 км/ч",             ["track", "40.0", "9.0", "0", "30", "9", "12", "1.1", "0", "0", "0"]),
  ("пешком 5 км/ч",            ["track", "40.0", "9.0", "5", "30", "9", "12", "1.1", "7.2", "0.4", "0"]),
  ("город 47 км/ч",            ["track", "40.0", "9.0", "47", "60", "9", "12", "1.1", "62", "3.2", "0"]),
  ("трасса 112 км/ч",          ["track", "40.0", "9.0", "112", "120", "10", "13", "0.9", "118", "27.4", "0"]),
  ("поезд 184 км/ч (3 цифры)", ["track", "40.0", "9.0", "184", "240", "10", "13", "0.9", "191", "88.0", "0"]),
  ("сигнал потерян",           ["lost", "40.0", "9.0", "47", "60", "1", "5", "99", "62", "3.2", "0"]),
  ("GPS не отвечает",          ["error", "40.0", "9.0", "0", "60", "0", "0", "99", "0", "0", "0"]),
]
def frame(sim, args, tag):
    ppm, txt = f'/tmp/cfx2_{tag}.ppm', f'/tmp/cfx2_{tag}.txt'
    subprocess.check_call([os.path.join(HERE, sim)] + args + [ppm, txt])
    from PIL import Image
    im = Image.open(ppm).convert('RGBA'); ov = Image.new('RGBA', im.size, (0, 0, 0, 0)); d = ImageDraw.Draw(ov)
    for line in open(txt, encoding='utf-8'):
        px, align, x, y, a, sc, rgb, s = line.rstrip('\n').split('\t', 7)
        px, align, x, y, a, sc = int(px), int(align), float(x), float(y), float(a), float(sc)
        # y is the TOP of the mask in the engine; the mock reports mid = 0.36*px
        yc = y + 0.36 * px * sc
        col = tuple(int(rgb[i:i+2], 16) for i in (0, 2, 4)) + (int(255 * max(0, min(1, a))),)
        d.text((x, yc), s, font=R.font(px * sc), fill=col, anchor='mm' if align == 1 else 'lm')
    return Image.alpha_composite(im, ov).convert('RGB')
if __name__ == '__main__':
    a = sys.argv[1:]; kind, out = a[0], a[1]; cols = 3; scale = 1.0
    if '--cols' in a: cols = int(a[a.index('--cols') + 1])
    if '--scale' in a: scale = float(a[a.index('--scale') + 1])
    scenes, sim = (NOISE, 'sim_noise') if kind == 'noise' else (SPEED, 'sim_speed')
    ims = [frame(sim, args, str(i)) for i, (cap, args) in enumerate(scenes)]
    w = int(240 * scale); pad = 8; rows = (len(ims) + cols - 1) // cols
    sheet = Image.new('RGB', (cols * (w + pad) + pad, rows * (w + pad + 16) + pad), (22, 22, 24)); dr = ImageDraw.Draw(sheet)
    for i, (im, (cap, _)) in enumerate(zip(ims, scenes)):
        x, y = pad + (i % cols) * (w + pad), pad + (i // cols) * (w + pad + 16)
        sheet.paste(im.resize((w, w), Image.LANCZOS) if scale != 1 else im, (x, y + 16))
        dr.text((x + 2, y), cap, font=R.font(11) if R.FONT else None, fill=(205, 205, 205))
    sheet.save(out); print(out, sheet.size)
