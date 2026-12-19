#!/usr/bin/env python3
"""render3.py — contact sheets of the alarm screens.   python3 hostsim/render3.py edit|ring|misc out.png [--cols N] [--scale S]"""
import sys, os
from PIL import Image, ImageDraw
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import render as R, render2 as R2
EDIT = [
  ("07:30 включён, покой",            ["edit", "t=3", "vh=7", "vm=30", "h=7", "m=30", "on=1", "until=492"]),
  ("07:30 выключен",                  ["edit", "t=3", "vh=7", "vm=30", "h=7", "m=30", "on=0"]),
  ("тянем часы (кольцо ярче)",        ["edit", "t=3", "vh=7.9", "vm=30", "h=8", "m=30", "ah=1", "rh=-0.6", "on=1", "until=552", "days=31"]),
  ("тянем минуты, между детентами",   ["edit", "t=3", "vh=7", "vm=41.6", "h=7", "m=42", "am=1", "rm=0.5", "on=1", "until=504"]),
  ("удержание: ускорение ×3",         ["edit", "t=3", "vh=7", "vm=12", "h=7", "m=12", "am=1", "lvl=3", "dir=1", "on=1"]),
  ("удержание слева: назад ×2",       ["edit", "t=3", "vh=7", "vm=48", "h=7", "m=48", "am=1", "lvl=2", "dir=-1", "on=1"]),
  ("00:00 (оба кольца на нуле)",      ["edit", "t=3", "vh=0", "vm=0", "h=0", "m=0", "on=1", "until=45", "days=0"]),
  ("23:59",                           ["edit", "t=3", "vh=23", "vm=59", "h=23", "m=59", "on=1", "until=1439", "days=96"]),
  ("18:45 по будням",                 ["edit", "t=3", "vh=18", "vm=45", "h=18", "m=45", "on=1", "until=2000", "days=31"]),
]
MISC = [
  ("повтор + отложка",                ["sheet", "days=31", "snz=10"]),
  ("повтор: нажат Сб",                ["sheet", "days=33", "snz=15", "press=5"]),
  ("повтор: один раз",                ["sheet", "days=0", "snz=5"]),
  ("«отложено» 0.3 с",                ["toast", "t=0.3", "until=460"]),
  ("«отложено» 0.9 с",                ["toast", "t=0.9", "until=460"]),
  ("«отложено» 1.6 с",                ["toast", "t=1.6", "until=460"]),
]
RING = [
  ("звонок 0.05 с (появление)",       ["ring", "t=0.05", "min=450", "days=31", "left=1"]),
  ("звонок 0.20 с (волна)",           ["ring", "t=0.20", "min=450", "days=31", "left=1"]),
  ("звонок 0.45 с",                   ["ring", "t=0.45", "min=450", "days=31", "left=0.95"]),
  ("звонок 0.70 с",                   ["ring", "t=0.70", "min=450", "days=31", "left=0.9"]),
  ("звонок 5.0 с",                    ["ring", "t=5.2", "min=450", "days=31", "left=0.7"]),
  ("отложен ×2, 40 с",                ["ring", "t=40.1", "min=450", "days=127", "sc=2", "left=0.4"]),
  ("нажата «Отложить»",               ["ring", "t=3.1", "min=450", "days=31", "press=1", "left=0.8"]),
  ("нажата «Выключить»",              ["ring", "t=3.1", "min=450", "days=31", "press=2", "left=0.8"]),
  ("последние 10 с до авто-отложки",  ["ring", "t=80.4", "min=450", "days=0", "left=0.11"]),
]
if __name__ == '__main__':
    a = sys.argv[1:]; kind, out = a[0], a[1]; cols = 3; scale = 1.0
    if '--cols' in a: cols = int(a[a.index('--cols') + 1])
    if '--scale' in a: scale = float(a[a.index('--scale') + 1])
    scenes = {'edit': EDIT, 'ring': RING, 'misc': MISC}[kind]
    ims = [R2.frame('sim_alarm', args, str(i)) for i, (cap, args) in enumerate(scenes)]
    w = int(240 * scale); pad = 8; rows = (len(ims) + cols - 1) // cols
    sheet = Image.new('RGB', (cols * (w + pad) + pad, rows * (w + pad + 16) + pad), (22, 22, 24)); dr = ImageDraw.Draw(sheet)
    for i, (im, (cap, _)) in enumerate(zip(ims, scenes)):
        x, y = pad + (i % cols) * (w + pad), pad + (i // cols) * (w + pad + 16)
        sheet.paste(im.resize((w, w), Image.LANCZOS) if scale != 1 else im, (x, y + 16)); dr.text((x + 2, y), cap, font=R.font(11) if R.FONT else None, fill=(205, 205, 205))
    sheet.save(out); print(out, sheet.size)
