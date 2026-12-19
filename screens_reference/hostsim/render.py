#!/usr/bin/env python3
"""render.py — run hostsim/sim for a list of times and build PNG frames + a contact sheet.
usage: render.py <pct> <ma> t1 t2 ... [-o sheet.png] [--cols N] [--scale S]"""
import subprocess, sys, os, glob
from PIL import Image, ImageDraw, ImageFont
HERE = os.path.dirname(os.path.abspath(__file__))
FONT = next(iter(glob.glob('/usr/share/fonts/truetype/google-fonts/ofl/montserrat/Montserrat\\[wght\\].ttf') + glob.glob('/usr/share/fonts/truetype/google-fonts/ofl/montserrat/Montserrat[[]wght[]].ttf')), None)
def font(px):
    f = ImageFont.truetype(FONT, max(6, int(round(px)))) if FONT else ImageFont.load_default()
    try: f.set_variation_by_name('Bold')
    except Exception: pass
    return f
def frame(t, pct, ma, tag='x'):
    ppm, txt = f'/tmp/cfx_{tag}.ppm', f'/tmp/cfx_{tag}.txt'
    subprocess.check_call([os.path.join(HERE, 'sim'), str(t), str(pct), str(ma), ppm, txt])
    im = Image.open(ppm).convert('RGBA'); ov = Image.new('RGBA', im.size, (0, 0, 0, 0)); d = ImageDraw.Draw(ov)
    for line in open(txt, encoding='utf-8'):
        px, align, x, y, a, sc, rgb, s = line.rstrip('\n').split('\t', 7)
        px, align, x, y, a, sc = int(px), int(align), float(x), float(y), float(a), float(sc)
        yc = y + 0.36 * px * sc
        col = tuple(int(rgb[i:i+2], 16) for i in (0, 2, 4)) + (int(255 * max(0, min(1, a))),)
        d.text((x, yc), s, font=font(px * sc), fill=col, anchor='mm' if align == 1 else 'lm')
    return Image.alpha_composite(im, ov).convert('RGB')
if __name__ == '__main__':
    a = sys.argv[1:]; out = 'sheet.png'; cols = 4; scale = 1
    if '-o' in a: i = a.index('-o'); out = a[i+1]; del a[i:i+2]
    if '--cols' in a: i = a.index('--cols'); cols = int(a[i+1]); del a[i:i+2]
    if '--scale' in a: i = a.index('--scale'); scale = float(a[i+1]); del a[i:i+2]
    pct, ma, ts = int(a[0]), float(a[1]), [float(x) for x in a[2:]]
    ims = [frame(t, pct, ma, str(i)) for i, t in enumerate(ts)]
    w = int(240 * scale); rows = (len(ims) + cols - 1) // cols; pad = 6
    sheet = Image.new('RGB', (cols * (w + pad) + pad, rows * (w + pad + 14) + pad), (22, 22, 24)); dr = ImageDraw.Draw(sheet)
    for i, (im, t) in enumerate(zip(ims, ts)):
        x, y = pad + (i % cols) * (w + pad), pad + (i // cols) * (w + pad + 14)
        sheet.paste(im.resize((w, w), Image.LANCZOS) if scale != 1 else im, (x, y + 14)); dr.text((x + 2, y), f't={t:.2f}s', fill=(200, 200, 200))
    sheet.save(out); print(out, sheet.size)
