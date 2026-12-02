# SPDX-License-Identifier: GPL-2.0-or-later (part of Yabause for the Wii U, see yabause/COPYING)
# Wii U Menu art from the Yabause logo (yabause-logo.png = yabause/src/cocoa/Yabause.icns at 512x512).
#   make_art.py <out-dir> [kit-tag]
# Writes icon.png (128x128), tv.png (1280x720), drc.png (854x480). A kit tag is drawn on the icon and the splash.
import os
import sys
from PIL import Image, ImageDraw, ImageFont

out = sys.argv[1]
tag = sys.argv[2] if len(sys.argv) > 2 else ''
logo = Image.open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'yabause-logo.png')).convert('RGBA')


def backdrop(w, h):
    # vertical gradient, light enough at the centre for the dark blue Y to stand out
    im = Image.new('RGB', (w, h))
    d = ImageDraw.Draw(im)
    for y in range(h):
        t = abs(y - h * 0.45) / (h * 0.55)
        t = min(1.0, t)
        d.line([(0, y), (w, y)], fill=(int(232 - 70 * t), int(236 - 70 * t), int(246 - 50 * t)))
    return im


def place(im, size, cx, cy):
    l = logo.resize((size, size), Image.LANCZOS)
    im.paste(l, (cx - size // 2, cy - size // 2), l)


def splash(w, h, name):
    im = backdrop(w, h)
    d = ImageDraw.Draw(im)
    s = int(h * 0.56)
    place(im, s, w // 2, int(h * 0.40))
    d.text((w // 2, int(h * 0.78)), 'YABAUSE', fill=(10, 10, 110), font=ImageFont.load_default(size=int(h * 0.09)), anchor='mm')
    sub = 'Sega Saturn emulator for Wii U' + (f'  -  {tag}' if tag else '')
    d.text((w // 2, int(h * 0.88)), sub, fill=(70, 70, 90), font=ImageFont.load_default(size=int(h * 0.04)), anchor='mm')
    im.save(os.path.join(out, name))


icon = backdrop(128, 128)
place(icon, 112 if not tag else 100, 64, 64 if not tag else 52)
if tag:
    d = ImageDraw.Draw(icon)
    d.rectangle([0, 104, 127, 127], fill=(10, 10, 110))
    d.text((64, 115), tag, fill=(255, 255, 255), font=ImageFont.load_default(size=18), anchor='mm')
icon.save(os.path.join(out, 'icon.png'))
splash(1280, 720, 'tv.png')
splash(854, 480, 'drc.png')
