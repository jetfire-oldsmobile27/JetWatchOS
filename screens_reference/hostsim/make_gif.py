#!/usr/bin/env python3
"""make_gif.py — turns /tmp/demo/f*.ppm|txt (from hostsim/demo_alarm) into an animated GIF + a filmstrip PNG."""
import sys, os, glob
from PIL import Image, ImageDraw
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import render as R
def load(i):
    im = Image.open(f'/tmp/demo/f{i:04d}.ppm').convert('RGBA'); ov = Image.new('RGBA', im.size, (0, 0, 0, 0)); d = ImageDraw.Draw(ov)
    for line in open(f'/tmp/demo/f{i:04d}.txt', encoding='utf-8'):
        px, align, x, y, a, sc, rgb, s = line.rstrip('\n').split('\t', 7); px, align, x, y, a, sc = int(px), int(align), float(x), float(y), float(a), float(sc)
        col = tuple(int(rgb[k:k+2], 16) for k in (0, 2, 4)) + (int(255 * max(0, min(1, a))),)
        d.text((x, y + 0.36 * px * sc), s, font=R.font(px * sc), fill=col, anchor='mm' if align == 1 else 'lm')
    return Image.alpha_composite(im, ov).convert('RGB')
n = len(glob.glob('/tmp/demo/f*.ppm')); frames = [load(i) for i in range(n)]
out_gif = sys.argv[1]; out_png = sys.argv[2]
pal = [f.quantize(colors=64, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE) for f in frames]
pal[0].save(out_gif, save_all=True, append_images=pal[1:], duration=50, loop=0, optimize=True, disposal=1)
print(out_gif, n, 'frames', os.path.getsize(out_gif) // 1024, 'KB')
# filmstrip: key moments (20 fps -> frame = t*20)
marks = [(0.9, 'покой'), (1.4, 'тянем минуты 1:1'), (2.5, '+20 мин, :50'), (3.2, 'тап справа: +3 ч'), (4.4, 'удержание…'), (5.4, '×2'), (6.9, '×3'), (8.4, '×4'), (9.5, 'отпустили: стоп'), (10.8, 'удержание слева: назад')]
cols = 5; w = 240; pad = 8; rows = (len(marks) + cols - 1) // cols
sheet = Image.new('RGB', (cols * (w + pad) + pad, rows * (w + pad + 16) + pad), (22, 22, 24)); dr = ImageDraw.Draw(sheet)
for k, (t, cap) in enumerate(marks):
    i = min(n - 1, int(t * 20)); x, y = pad + (k % cols) * (w + pad), pad + (k // cols) * (w + pad + 16)
    sheet.paste(frames[i], (x, y + 16)); dr.text((x + 2, y), f't={t:.1f}s  {cap}', font=R.font(11) if R.FONT else None, fill=(205, 205, 205))
sheet.save(out_png); print(out_png, sheet.size)
