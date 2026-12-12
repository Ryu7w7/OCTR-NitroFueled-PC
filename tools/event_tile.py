#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The Grand Prix's event challenges picture (tools/gp_event.png, 328x328): a picture cut at its bottom, over a light
blue burst like the game's own event pictures. tools/gp_menu.py puts it in the game's texture.
    python tools/event_tile.py <picture.png> [tools/gp_event.png]
12/10: Angel Cortex (the user's "cortex-Select" picture, tools/skin_art/cortex_angel_select.png)."""
import math
import random
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

SIZE = 328
OUTLINE = 3
# the box the picture keeps to: the game's own event pictures leave ~15 px at the sides, and the frame covers a little
# more (a picture to the edges stuck out of it, 12/12)
LEFT, TOP, RIGHT, BOTTOM = 26, 8, 302, 316


def burst(size, seed=7):
    """a light blue burst, white in the middle, on a transparent size x size picture"""
    big = size * 4; c = big / 2
    rnd = random.Random(seed)
    mask = Image.new('L', (big, big), 0); d = ImageDraw.Draw(mask)
    spikes = 16; pts = []
    for k in range(spikes):
        a = 2 * math.pi * k / spikes + rnd.uniform(-0.08, 0.08)
        tip = big * rnd.uniform(0.40, 0.50)
        pts.append((c + tip * math.cos(a), c + tip * math.sin(a)))
        b = a + math.pi / spikes
        r_in = big * rnd.uniform(0.20, 0.26)
        pts.append((c + r_in * math.cos(b), c + r_in * math.sin(b)))
    d.polygon(pts, fill=255)
    grad = Image.new('RGBA', (big, big))
    gp = grad.load()
    for y in range(0, big, 2):
        for x in range(0, big, 2):
            t = min(1.0, math.hypot(x - c, y - c) / (big * 0.48))
            col = (int(255 - 175 * t), int(255 - 80 * t), 255, 255)
            gp[x, y] = col; gp[x + 1, y] = col; gp[x, y + 1] = col; gp[x + 1, y + 1] = col
    grad.putalpha(mask)
    return grad.resize((size, size), Image.LANCZOS)


def tile(png, size=SIZE):
    """png scaled to the box's width, cut at its bottom, outlined, over the burst"""
    src = Image.open(png).convert('RGBA'); src = src.crop(src.getbbox())
    width, height = RIGHT - LEFT, BOTTOM - TOP
    scale = width / src.width
    pic = src.resize((round(src.width * scale), round(src.height * scale)), Image.LANCZOS)
    if pic.height > height:
        pic = pic.crop((0, 0, pic.width, height))
    ring = pic.getchannel("A").point(lambda a: 255 if a >= 96 else 0).filter(ImageFilter.MaxFilter(2 * OUTLINE + 1))
    outline = Image.new('RGBA', pic.size, (10, 20, 40, 0)); outline.putalpha(ring)
    canvas = Image.new('RGBA', (size, size))
    canvas.alpha_composite(burst(width), (LEFT, TOP + (height - width) // 2))
    x, y = LEFT + (width - pic.width) // 2, BOTTOM - pic.height
    canvas.alpha_composite(outline, (x, y)); canvas.alpha_composite(pic, (x, y))
    return canvas


if __name__ == '__main__':
    target = Path(sys.argv[2]) if len(sys.argv) > 2 else Path(__file__).with_name('gp_event.png')
    tile(sys.argv[1]).save(target)
    print(target)
