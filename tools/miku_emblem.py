#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The emblem of Miku's invincibility mask (tools/miku_look.py): a musical note with a crescent, a ring and three
sparkles, outlined in black. Drawn here: its HUD icon, its 3D mesh (each piece cut out with its own thickness) and the
mesh's textures (colour and glow).

Picture space: 256x256, y down. Mesh space, the game's mask's: x its depth (the front is +x), y to the right seen from
the front, z up."""
import math

from PIL import Image, ImageChops, ImageDraw, ImageFilter

SIZE, SCALE = 256, 4                # the drawing's units; drawn SCALE times bigger
LINE = 5.0                          # the outline's width
TEAL, PINK, YELLOW = (86, 207, 214), (241, 98, 156), (255, 205, 92)
GLOW = 0.6                          # the light the mesh gives off, of its colours
CUT = (34, 96, 196)                  # the cuts' blue
DARK = 0.82                         # the shade at the bottom of the note's head


def bezier(p0, p1, p2, p3, n=40):
    out = []
    for i in range(n + 1):
        t = i / n
        k = (1 - t) ** 3, 3 * (1 - t) ** 2 * t, 3 * (1 - t) * t * t, t ** 3
        out.append(tuple(sum(a * p[j] for a, p in zip(k, (p0, p1, p2, p3))) for j in (0, 1)))
    return out


def ellipse(cx, cy, a, b, degrees=0.0, n=160):
    t = math.radians(degrees)
    return [(cx + a * math.cos(u) * math.cos(t) - b * math.sin(u) * math.sin(t),
             cy + a * math.cos(u) * math.sin(t) + b * math.sin(u) * math.cos(t))
            for u in (2 * math.pi * i / n for i in range(n))]


def crescent():
    (ax, ay, ar), (bx, by, br) = (116, 134, 84), (137, 124, 74)
    outer = [p for p in ellipse(ax, ay, ar, ar, n=720) if math.hypot(p[0] - bx, p[1] - by) > br]
    inner = [p for p in ellipse(bx, by, br, br, n=720) if math.hypot(p[0] - ax, p[1] - ay) < ar]

    def joined(points):      # the arc from its one end to the other
        gap = max(range(len(points)), key=lambda i: math.dist(points[i - 1], points[i]))
        return points[gap:] + points[:gap]
    outer, inner = joined(outer), joined(inner)
    if math.dist(outer[-1], inner[0]) > math.dist(outer[-1], inner[-1]):
        inner.reverse()
    return outer + inner


def sparkle(cx, cy, r):
    out = []
    for i in range(4):
        a, b = math.pi / 2 * i, math.pi / 2 * (i + 1)
        ends = [(cx + k * math.cos(t), cy + k * math.sin(t)) for k, t in ((r, a), (r * .3, a), (r * .3, b), (r, b))]
        out += bezier(*ends, 14)[:-1]
    return out


NOTE = (ellipse(101, 190, 33, 25, -20), [(116, 190), (133, 184), (158, 64), (140, 50)],
        bezier((140, 50), (160, 78), (206, 88), (199, 152)) + bezier((199, 152), (194, 122), (170, 108), (143, 112)))
# back to front: (its shapes, a hole, its colour, half its thickness in the mesh, the points of its cut)
PIECES = (
    {'shapes': (ellipse(128, 138, 116, 37, -24),), 'hole': ellipse(131, 135, 95, 21, -24), 'colour': PINK, 'depth': 3.0,
     'points': (46, 36)},
    {'shapes': (crescent(),), 'colour': TEAL, 'depth': 5.0, 'points': (46,)},
    {'shapes': NOTE, 'colour': TEAL, 'depth': 8.0, 'points': (64,), 'shade': ellipse(108, 202, 40, 20, -20)},
    {'shapes': (sparkle(190, 42, 24),), 'colour': YELLOW, 'depth': 5.5, 'points': (28,)},
    {'shapes': (sparkle(226, 66, 17),), 'colour': TEAL, 'depth': 5.5, 'points': (24,)},
    {'shapes': (sparkle(98, 92, 19),), 'colour': PINK, 'depth': 5.5, 'points': (24,)},
)


def drawn(piece, size=SIZE * SCALE):
    """(mask of the piece with its outline, mask of its colour)"""
    k = size / SIZE
    body, whole = Image.new('L', (size, size), 0), Image.new('L', (size, size), 0)
    paint, line = ImageDraw.Draw(body), ImageDraw.Draw(whole)

    def stroke(points):
        r = LINE * k
        closed = [(x * k, y * k) for x, y in points] + [(points[0][0] * k, points[0][1] * k)]
        line.line(closed, fill=255, width=round(2 * r))
        for x, y in closed:
            line.ellipse((x - r, y - r, x + r, y + r), fill=255)
    for shape in piece['shapes']:
        paint.polygon([(x * k, y * k) for x, y in shape], fill=255)
    if 'hole' in piece:
        paint.polygon([(x * k, y * k) for x, y in piece['hole']], fill=0)
        stroke(piece['hole'])
    for shape in piece['shapes']:
        stroke(shape)
    return ImageChops.lighter(whole, body), body


def painted(canvas, piece):
    whole, body = drawn(piece, canvas.width)
    canvas.paste((0, 0, 0, 255), (0, 0), whole)
    canvas.paste((*piece['colour'], 255), (0, 0), body)
    if 'shade' in piece:
        k = whole.width / SIZE
        shade = Image.new('L', whole.size, 0)
        ImageDraw.Draw(shade).polygon([(x * k, y * k) for x, y in piece['shade']], fill=255)
        canvas.paste((*(int(c * DARK) for c in piece['colour']), 255), (0, 0), ImageChops.multiply(shade, body))


def icon(size=256):
    """the HUD's icon, RGBA"""
    canvas = Image.new('RGBA', (SIZE * SCALE,) * 2, (0, 0, 0, 0))
    for piece in PIECES:
        painted(canvas, piece)
    return canvas.resize((size, size), Image.LANCZOS)


# --- the mesh ---------------------------------------------------------------------------------------------------
def contour(mask):
    """the outer border of the mask's shape, clockwise on the picture (Moore neighbours), in picture units"""
    w, h = mask.size
    data = mask.load()
    start = next((x, y) for y in range(h) for x in range(w) if data[x, y])
    around = ((1, 0), (1, 1), (0, 1), (-1, 1), (-1, 0), (-1, -1), (0, -1), (1, -1))
    at, came, out = start, 4, []
    while True:
        out.append(at)
        for i in range(1, 9):
            d = (came + i) % 8
            x, y = at[0] + around[d][0], at[1] + around[d][1]
            if 0 <= x < w and 0 <= y < h and data[x, y]:
                at, came = (x, y), (d + 4) % 8
                break
        if at == start and len(out) > 2:
            break
    k = SIZE / w
    return [((x + .5) * k, (y + .5) * k) for x, y in out]


def simplified(points, count):
    """a closed line of count points: the ones whose loss changes it the most"""
    n = len(points)
    points = [tuple(sum(points[(i + j) % n][k] for j in range(-3, 4)) / 7 for k in (0, 1)) for i in range(0, n, 2)]
    while len(points) > count:
        n = len(points)

        def loss(i):
            (ax, ay), (bx, by), (cx, cy) = points[i - 1], points[i], points[(i + 1) % n]
            return abs((bx - ax) * (cy - ay) - (cx - ax) * (by - ay))
        # the half with the least loss at a time, never two neighbours
        drop, last = set(), None
        for i in sorted(range(n), key=loss)[:max(1, min(n - count, n // 8))]:
            if i - 1 not in drop and (i + 1) % n not in drop and not (i == 0 and n - 1 in drop):
                drop.add(i)
        points = [p for i, p in enumerate(points) if i not in drop]
    return points


def area(points):
    return sum(points[i - 1][0] * p[1] - p[0] * points[i - 1][1] for i, p in enumerate(points)) / 2


def triangles(outer, hole=None):
    """([the points], [(a, b, c)]) of a shape with one hole or none, by ear clipping"""
    ring = outer if area(outer) > 0 else outer[::-1]
    points, order = list(ring), list(range(len(ring)))
    if hole:
        hole = hole if area(hole) < 0 else hole[::-1]
        a, b = min(((i, j) for i in range(len(ring)) for j in range(len(hole))), key=lambda p: math.dist(ring[p[0]], hole[p[1]]))
        first = len(points)
        points += hole
        order = order[:a + 1] + [first + (b + j) % len(hole) for j in range(len(hole) + 1)] + order[a:]
    out = []

    def cross(o, p, q):
        return (p[0] - o[0]) * (q[1] - o[1]) - (p[1] - o[1]) * (q[0] - o[0])
    while len(order) > 3:
        best = None
        for i in range(len(order)):
            ia, ib, ic = order[i - 1], order[i], order[(i + 1) % len(order)]
            a, b, c = points[ia], points[ib], points[ic]
            if cross(a, b, c) <= 1e-9:
                continue
            if any(cross(a, b, p) >= 0 and cross(b, c, p) >= 0 and cross(c, a, p) >= 0
                   for j in order if j not in (ia, ib, ic) for p in (points[j],) if p not in (a, b, c)):
                continue
            sides = math.dist(a, b) ** 2 + math.dist(b, c) ** 2 + math.dist(c, a) ** 2
            quality = cross(a, b, c) / sides
            if best is None or quality > best[0]:
                best = quality, i
        if best is None:
            raise ValueError('the shape crosses itself')
        i = best[1]
        out.append((order[i - 1], order[i], order[(i + 1) % len(order)]))
        del order[i]
    return points, out + [tuple(order)]


CELLS = 3                           # the texture has a cell per piece, CELLS a side, and the last one is the cuts'


def box(piece):
    """(left, top, side) of the square of the picture a piece's cell shows"""
    points = [p for shape in piece['shapes'] for p in shape]
    low, high = [[f(p[k] for p in points) for k in (0, 1)] for f in (min, max)]
    side = max(b - a for a, b in zip(low, high)) + 4 * LINE
    return (low[0] + high[0] - side) / 2, (low[1] + high[1] - side) / 2, side


def cell_uv(index, x, y):
    """the texture coordinates of a picture point in its piece's cell (the texture's first row is its bottom)"""
    left, top, side = box(PIECES[index])
    return (index % CELLS + (x - left) / side) / CELLS, 1 - (index // CELLS + (y - top) / side) / CELLS


def atlas(size=512):
    """(colour, glow) RGB pictures of the mesh's texture"""
    side, big = 4 * size // CELLS, SIZE * SCALE
    sheet = Image.new('RGBA', (side * CELLS,) * 2, (0, 0, 0, 255))
    for i, piece in enumerate(PIECES):
        cell = Image.new('RGBA', (big, big), (0, 0, 0, 255))
        painted(cell, piece)
        left, top, width = (v * SCALE for v in box(piece))
        cell = cell.transform((side, side), Image.EXTENT, (left, top, left + width, top + width), Image.BICUBIC)
        black = Image.new('RGBA', (side, side), (0, 0, 0, 255))
        black.alpha_composite(cell)
        sheet.paste(black, (i % CELLS * side, i // CELLS * side))
    sheet.paste((*CUT, 255), (side * (CELLS - 1), side * (CELLS - 1), side * CELLS, side * CELLS))
    colour = sheet.convert('RGB').resize((size, size), Image.LANCZOS)
    return colour, colour.point(lambda v: int(v * GLOW))


def mesh(center=(0.0, 14.0), half=43.0):
    """([(position, normal, uv, tangent)], [(a, b, c)]): counter-clockwise seen from outside; center (y, z) and half the
    size of the picture's square"""
    vertices, faces = [], []

    def place(p, x):
        return x, center[0] + (p[0] / SIZE * 2 - 1) * half, center[1] - (p[1] / SIZE * 2 - 1) * half
    for index, piece in enumerate(PIECES):
        whole, _body = drawn(piece, SIZE * 2)
        whole = whole.point(lambda v: 255 if v > 127 else 0)
        lines = [simplified(contour(whole), piece['points'][0])]
        if 'hole' in piece:
            outside = whole.copy()
            ImageDraw.floodfill(outside, (0, 0), 255)
            lines.append(simplified(contour(ImageChops.invert(outside)), piece['points'][1]))
        points, cut = triangles(*lines)
        depth = piece['depth']
        for side in (1, -1):
            first = len(vertices)
            vertices += [(place(p, side * depth), (float(side), 0.0, 0.0), cell_uv(index, *p), (0.0, 1.0, 0.0)) for p in points]
            # on the picture y goes down: a positive turn there is clockwise seen from the front
            faces += [tuple(first + i for i in (t[::-1] if side > 0 else t)) for t in cut]
        plain = (CELLS - 0.5) / CELLS, 0.5 / CELLS
        for n, line in enumerate(lines):
            line = line if (area(line) > 0) == (n == 0) else line[::-1]
            first, count = len(vertices), len(line)
            for i, p in enumerate(line):
                a, b = line[i - 1], line[(i + 1) % count]
                ty, tz = b[0] - a[0], -(b[1] - a[1])
                length = math.hypot(ty, tz) or 1.0
                ty, tz = ty / length, tz / length
                for x in (depth, -depth):
                    vertices.append((place(p, x), (0.0, -tz, ty), plain, (0.0, ty, tz)))
            for i in range(count):
                a, b = first + 2 * i, first + 2 * ((i + 1) % count)
                faces += [(a, b, a + 1), (b, b + 1, a + 1)]
    return vertices, faces
