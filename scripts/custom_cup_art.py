#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The custom Cups' pictures (src/runtime_custom_cups.c) for the game's Cup screen.

A game Cup shows one picture of its four tracks: CupSelect_materials::LevelImage_<Cup> (in
materialinstances/ui/cupselect_materials.igz, update2.pak), whose texture is a 1288x1080 BC3 grid
(Wumpa Cup's: textures/...!octane_ui_raceselect_bg_wumpacup`tga,101.igz in
juicedomain_startscreen.pak): the four tracks' own track select pictures, each turned a few degrees
in its own cell, on a pale blue ground. A custom Cup is made at the player's will, so its picture is
made here at launch, from the saved Cups (custom_cups.txt beside BB_CONFIG, the runtime's file):

  - each Cup i (the first SLOTS) gets a texture of its own, a copy of Wumpa's with its four tracks'
    pictures in the cells, written to <out>/custom-cup-art/ and served as a file of the port's own
    (BB_CONTENT_FILES: textures/...!octane_ui_raceselect_bg_octrcustom<i>`tga,101.igz);
  - cupselect_materials.igz gets a material LevelImage_OCTRCustom<i> for it, a copy of
    LevelImage_WumpaCup with its texture changed (by archive patch, in every copy the game loads);
  - the runtime gets a handle to that material from the game's own Cup data, the way the game Cups
    have theirs: systemData.igz's Cup list (CSystemData +0x188) keeps its 16 Cups and its capacity
    grows by SLOTS; past its count, entry 16 + i (capacity - SLOTS + i) is a copy of Wumpa's Cup
    object (COctaneCupSelectDataList, _refName "OCTRCustom<i>") whose picture field (+0x58,
    _cupBackground1) is the handle to LevelImage_OCTRCustom<i>; null for a slot without a picture.
    Nothing of the game reads a list past its count. The Cup object's own spare fields are not used:
    the class metadata (USA 1.21, 0x199619a) names them, +0x48 is _cupColor (not a handle) and
    +0x60..+0x70 are _cupBackground2..4, handles the Cup screen may read.
  - <out>/custom-cup-art/slots.txt says which Cup each slot was made for ("i|name|4 tracks", as
    the runtime writes custom_cups.txt): a Cup made or changed in game has no picture before the
    next launch (BB_CUSTOM_CUP_ART names the file).

Each track's picture is found through the game's data, not its name (Nina's Nightmare's is
octane_ui_raceselect_bg_ninasnigthmare): its zone info (maps/octane/<zone>/<zone>_zoneinfo.igz)
-> CZoneInfo +0x1b8 (COctaneLevelSelectData) -> its handle LevelSelect_materials::LevelImage_<x>
-> that material's texture (its 'image' handle names the texture file). A port track
(scripts/track_content.py) brings its own picture (track.json "background"). A track without one
leaves its cell plain.

Pure Python (the portable package's Python has no image libraries): the pictures are decoded at half
size (one 2x2 average per BC1 quarter block), each cell sampled bilinearly from it and the grid
encoded again (scripts/track_content.py bc3_picture). Made again only when a Cup, the game's files or
this script change: some seconds per Cup.

usage: custom_cup_art.py GAME --out OUT --cups custom_cups.txt [--preview grid.png [--slot N]]
"""
import argparse
import hashlib
import json
import math
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import archive_patch  # noqa: E402
import season_art  # noqa: E402
import track_content  # noqa: E402
from racer_registry import MASK, File  # noqa: E402

SLOTS = 16
CUPS_FILE = 'custom_cups.txt'
FOLDER = 'custom-cup-art'
NAMESPACE = 'CupSelect_materials'
MATERIALS = 'materialinstances/ui/cupselect_materials.igz'
SYSTEM = 'loosedata/systemdata.igz'
TEMPLATE_MATERIAL = 'LevelImage_WumpaCup'
TEMPLATE_CUP = 'wumpaCup'
GRID = ('textures/guistandard_diffuse,textures@!ui!octane!raceselect!'
        'octane_ui_raceselect_bg_wumpacup`tga,101.igz')
# The texture's source name (a label, data/.../octane_ui_raceselect_bg_wumpacup.tga): each copy gets
# its own of the same length (octrcup<slot in hex>), so the file keeps its layout.
GRID_LABEL = 'wumpacup'
# Where each picture can be: the update archives (a mod's first), then the menus' own.
PICTURE_ARCHIVES = ('update2.pak', 'update.pak', 'juicedomain_startscreen.pak',
                    'juicedomain_onlinemenus.pak', 'juicedomain_permanent.pak')
LEVEL_MATERIALS = 'materialinstances/ui/levelselect_materials.igz'
ZONE_SELECT = 0x1b8   # CZoneInfo: its COctaneLevelSelectData (icon, picture, background handles)
CUP_LIST = 0x188      # CSystemData: the Cups (COctaneCupSelectDataListList)
CUP_REF_NAME = 0x28   # COctaneCupSelectDataList: _refName
CUP_PICTURE = 0x58    # COctaneCupSelectDataList: _cupBackground1, the 4-track picture's handle

# The grid, measured on Wumpa Cup's (pixel indices, the texture's rows as stored: from the bottom
# up, so the stored top is the screen's bottom). Each border line was fitted to the pale blue gaps
# (within 1.5 pixels over its whole length): 'v' lines are x = a * y + b, 'h' lines y = a * x + b.
GROUND = (230, 246, 255)
LINES = {
    'left_cells_right': ('v', -0.117124, 625.698),
    'right_cells_left': ('v', -0.132970, 649.075),
    'top_left_bottom': ('h', 0.112016, 458.720),       # stored top: the screen's bottom
    'bottom_left_top': ('h', 0.085485, 479.427),
    'top_right_bottom': ('h', 0.024483, 490.838),
    'bottom_right_top': ('h', 0.062342, 475.528),
    'bottom_right_right': ('v', -0.093340, 1349.916),
}
# The cells in the Cup's track order (the screen's reading order: top left, top right, bottom left,
# bottom right; in the stored rows bottom left, bottom right, top left, top right), each as
# (line, side of it the cell is on).
CELLS = (
    (('left_cells_right', 'before'), ('bottom_left_top', 'after')),
    (('right_cells_left', 'after'), ('bottom_right_top', 'after'), ('bottom_right_right', 'before')),
    (('left_cells_right', 'before'), ('top_left_bottom', 'before')),
    (('right_cells_left', 'after'), ('top_right_bottom', 'before')),
)


def say(message):
    print(f'Custom Cup pictures: {message}')


# --- the saved Cups (as src/runtime_custom_cups.c reads them) -------------------------------------

TRACK = re.compile(r'[A-Za-z0-9_\-./]+\Z')


def clean_name(name):
    """custom_cup_clean_name: printable ASCII but '|', single spaces, at most 24 characters."""
    out = ''
    for c in name:
        if not 32 <= ord(c) <= 126 or c == '|' or (c == ' ' and (not out or out[-1] == ' ')):
            continue
        if len(out) == 24:
            break
        out += c
    return out.rstrip(' ')


def track_path(track):
    """custom_cup_track_path: a map path (octane/<id>/<id> for a bare id), or None."""
    if not track or not TRACK.match(track) or track[0] == '/' or track[-1] == '/' or '..' in track or '//' in track:
        return None
    path = track if '/' in track else f'octane/{track}/{track}'
    return path if len(path) < 96 else None


def parse_line(line):
    """(name, [4 tracks]) of one line of custom_cups.txt, or None (custom_cup_parse_line)."""
    fields = line.strip(' \t\r\n').split('|')
    if len(fields) != 5:
        return None
    name = clean_name(fields[0])
    tracks = [track_path(t.strip(' \t\r\n')) for t in fields[1:]]
    if not name or None in tracks or len(set(tracks)) != 4:
        return None
    return name, tracks


def read_cups(path):
    """The saved Cups in the runtime's order (runtime_custom_cups_load): [(name, [4 tracks])]."""
    try:
        text = Path(path).read_text(encoding='utf-8', errors='replace')
    except FileNotFoundError:
        return []
    cups = []
    for line in text.splitlines():
        line = line.strip(' \t\r\n')
        if line and not line.startswith('#'):
            cup = parse_line(line)
            if cup:
                cups.append(cup)
    return cups


def cups_path(config):
    """custom_cups.txt beside the settings file (runtime_custom_cups_path)."""
    return Path(config).parent / CUPS_FILE


def material_name(slot):
    return f'LevelImage_OCTRCustom{slot}'


def image_name(slot):
    return f'GuiStandard_diffuse,textures@!ui!Octane!RaceSelect!octane_ui_raceselect_bg_octrcustom{slot}`tga,101'


def texture_path(slot):
    return f'textures/{image_name(slot)}.igz'


def zone_of(track):
    return track.rsplit('/', 1)[-1].lower()


# --- the game's files -----------------------------------------------------------------------------

def search_order(game):
    from mod_file_paths import extra_updates
    return list(reversed(extra_updates(game))) + list(PICTURE_ARCHIVES)


def newest_files(game, wanted):
    """{logical (lower case): bytes}: the newest copy of each wanted file (a mod's update archives
    first, then the game's update and menu archives)."""
    from graphics_tab import Archive
    from mod_file_paths import resolve
    found, wanted = {}, {w.lower() for w in wanted}
    for name in search_order(game):
        path = resolve(Path(game) / 'archives' / name)
        if not path.is_file() or wanted <= set(found):
            continue
        archive = Archive(path)
        try:
            for i in range(len(archive.names)):
                low = archive.logical(i).lower()
                if low in wanted and low not in found:
                    found[low] = archive.read(i)
        finally:
            archive.f.close()
    return found


def export(g, name):
    named = dict(g.roots()[2])
    if name not in named:
        raise ValueError(f'no {name} in the file')
    return named[name]


def handles_in(g, start, length):
    """[(site, (name, namespace))] of the handles between start and start + length."""
    return [(site, g.handle(g.u32(site))) for tag, site in g.sites_in(start, length) if tag == 'RHND']


def material_image(g, material):
    """The texture a menu material shows: the 'image' handle's namespace (the texture's name) of the
    first igGraphicsTexture it reaches (its graphics object set lists it)."""
    todo, seen = [material], set()
    while todo:
        o = todo.pop(0)
        if o in seen or o not in g.typed:
            continue
        seen.add(o)
        kind, size = g.typed[o], g.size(o)
        if kind == 'igGraphicsTexture':
            for _site, (name, space) in handles_in(g, o, size):
                if name == 'image':
                    return space
        for tag, site in g.sites_in(o, size):
            if tag != 'ROFS':
                continue
            ref = g.ref(site)
            if ref in g.typed:
                todo.append(ref)
            elif site - o == 0x20:   # a set's or list's memory (+0x18 its size): its members
                length = g.u64(o + 0x18) & 0xFFFFFFFF
                todo += [g.ref(s) for t, s in g.sites_in(ref, length) if t == 'ROFS']
    return None


def picture_sources(game, zones):
    """{zone: ('texture', bytes) | ('png', path)}: each track's track select picture, the one its
    zone info's level select data shows (LevelImage_<x>); a zone without one is left out."""
    sources = {}
    try:
        for folder, m in track_content.packages():
            if m.get('background') and track_content.zone(m) in zones:
                sources[track_content.zone(m)] = ('png', folder / m['background'])
    except (OSError, ValueError, KeyError):
        pass
    todo = [z for z in zones if z not in sources]
    if not todo:
        return sources
    infos = newest_files(game, {f'maps/octane/{z}/{z}_zoneinfo.igz' for z in todo} | {LEVEL_MATERIALS})
    if LEVEL_MATERIALS not in infos:
        say('no level select materials in the archives')
        return sources
    levels = File(infos[LEVEL_MATERIALS])
    images = {}
    for z in todo:
        blob = infos.get(f'maps/octane/{z}/{z}_zoneinfo.igz')
        if blob is None:
            say(f'{z}: no zone info in the archives')
            continue
        try:
            info = File(blob)
            zone = info.find('CZoneInfo')
            select = info.ref(zone + ZONE_SELECT)
            if info.typed.get(select) != 'COctaneLevelSelectData':
                raise ValueError('unexpected zone info')
            picture = [name for _site, (name, space) in handles_in(info, select, info.size(select))
                       if space == 'LevelSelect_materials' and name.startswith('LevelImage_')]
            if not picture:
                raise ValueError('no track select picture in its zone info')
            image = material_image(levels, export(levels, picture[0]))
            if image is None:
                raise ValueError(f'{picture[0]} has no texture')
            images[z] = f'textures/{image}.igz'.lower()
        except (ValueError, KeyError, IndexError, struct.error) as error:
            say(f'{z}: {error}')
    textures = newest_files(game, set(images.values()))
    for z, path in images.items():
        if path in textures:
            sources[z] = ('texture', textures[path])
        else:
            say(f'{z}: {path} is not in the archives')
    return sources


# --- pictures ---------------------------------------------------------------------------------------

class Picture:
    """A picture at half size, its rows as the game stores them (from the bottom up), RGB."""

    def __init__(self, width, height, rgb):
        self.width, self.height, self.rgb = width, height, rgb

    @classmethod
    def from_texture(cls, blob):
        """A BC1 or BC3 texture (PS4 tiling), each 2x2 pixels averaged."""
        width, height, at, size, _levels = season_art.image(blob)
        across, down = season_art.block_grid(width, height)
        stride = 16 if size >= across * down * 16 else 8
        if size < across * down * stride:
            raise ValueError('unexpected picture format')
        w2, h2 = (width + 1) // 2, (height + 1) // 2
        rgb = bytearray(w2 * h2 * 3)
        colour = at + (8 if stride == 16 else 0)
        for by in range((height + 3) // 4):
            for bx in range((width + 3) // 4):
                block = colour + season_art.tiled_index(bx, by, across) * stride
                c = season_art.decode_colours(blob[block:block + 8])
                for qy in (0, 1):
                    y = by * 2 + qy
                    if y >= h2:
                        continue
                    for qx in (0, 1):
                        x = bx * 2 + qx
                        if x >= w2:
                            continue
                        i = qy * 8 + qx * 2
                        p, q, r, s = c[i], c[i + 1], c[i + 4], c[i + 5]
                        o = (y * w2 + x) * 3
                        rgb[o] = (p[0] + q[0] + r[0] + s[0] + 2) >> 2
                        rgb[o + 1] = (p[1] + q[1] + r[1] + s[1] + 2) >> 2
                        rgb[o + 2] = (p[2] + q[2] + r[2] + s[2] + 2) >> 2
        return cls(w2, h2, rgb)

    @classmethod
    def from_png(cls, path):
        """A PNG (rows from the top down, as track.json's "background"), turned to the stored order."""
        width, height, rgba = track_content.read_png(path)
        w2, h2 = width // 2, height // 2
        if not w2 or not h2:
            raise ValueError('too small a picture')
        rgb = bytearray(w2 * h2 * 3)
        for y in range(h2):
            top = (height - 2 - 2 * y) * width * 4    # stored row y: the PNG's rows from the bottom up
            for x in range(w2):
                a, b = top + 8 * x, top + width * 4 + 8 * x
                o = (y * w2 + x) * 3
                for k in range(3):
                    rgb[o + k] = (rgba[a + k] + rgba[a + 4 + k] + rgba[b + k] + rgba[b + 4 + k] + 2) >> 2
        return cls(w2, h2, rgb)


def edge(line, side):
    """(A, B, C): A * x + B * y + C >= 0 on the cell's side of line, as a distance in pixels."""
    kind, a, b = LINES[line]
    if kind == 'v':   # x = a * y + b: 'before' left of it
        coefficients = (-1.0, a, b) if side == 'before' else (1.0, -a, -b)
    else:             # y = a * x + b: 'before' above it (smaller y)
        coefficients = (a, -1.0, b) if side == 'before' else (-a, 1.0, -b)
    n = math.hypot(coefficients[0], coefficients[1])
    return tuple(v / n for v in coefficients)


def angle(line):
    """The turn of a border line (radians; y down): the cells' pictures turn with their borders."""
    kind, a, _b = LINES[line]
    return math.atan(-a) if kind == 'v' else math.atan(a)


def clip(polygon, e):
    """The polygon's part on e's side (Sutherland-Hodgman)."""
    A, B, C = e
    out = []
    for i, p in enumerate(polygon):
        q = polygon[(i + 1) % len(polygon)]
        dp, dq = A * p[0] + B * p[1] + C, A * q[0] + B * q[1] + C
        if dp >= 0:
            out.append(p)
        if (dp >= 0) != (dq >= 0):
            t = dp / (dp - dq)
            out.append((p[0] + t * (q[0] - p[0]), p[1] + t * (q[1] - p[1])))
    return out


def cell_transform(cell, width, height, picture):
    """(cos, sin, scale, centre x, centre y): the picture turned as the cell's borders and as small
    as covers the cell's part of the grid, centred on it (the game's cells show the middle of each
    track's picture at about half size)."""
    turn = sum(angle(line) for line, _side in cell) / len(cell)
    cos, sin = math.cos(turn), math.sin(turn)
    polygon = [(-0.5, -0.5), (width - 0.5, -0.5), (width - 0.5, height - 0.5), (-0.5, height - 0.5)]
    for line, side in cell:
        polygon = clip(polygon, edge(line, side))
    # the cell in the picture's own axes
    us = [cos * x + sin * y for x, y in polygon]
    vs = [-sin * x + cos * y for x, y in polygon]
    u, v = (min(us) + max(us)) / 2, (min(vs) + max(vs)) / 2
    scale = 1.01 * max((max(us) - min(us)) / (2 * picture.width), (max(vs) - min(vs)) / (2 * picture.height))
    return cos, sin, scale, cos * u - sin * v, sin * u + cos * v


def compose(pictures, width=1288, height=1080):
    """The grid (RGB, rows as stored) of up to four Pictures (None: a plain cell)."""
    rgb = bytearray(bytes(GROUND) * (width * height))
    for cell, picture in zip(CELLS, pictures):
        edges = [edge(line, side) for line, side in cell]
        if picture is None:
            picture = Picture(1, 1, bytes((120, 140, 170)))
        cos, sin, scale, cx, cy = cell_transform(cell, width, height, picture)
        pw, ph, src = picture.width, picture.height, picture.rgb
        k = 1 / (2 * scale)   # half-size picture pixels per grid pixel
        du, dv = cos * k, -sin * k
        for y in range(height):
            # where the cell is on this row: wholly (distance >= 0.5) and partly (> -0.5)
            lo, hi, plo, phi = 0.0, width - 1.0, 0.0, width - 1.0
            for A, B, C in edges:
                base = B * y + C
                if A > 1e-9:
                    lo, plo = max(lo, (0.5 - base) / A), max(plo, (-0.5 - base) / A)
                elif A < -1e-9:
                    hi, phi = min(hi, (0.5 - base) / A), min(phi, (-0.5 - base) / A)
                elif base < 0.5:
                    lo, hi = 1.0, 0.0
                    if base <= -0.5:
                        plo, phi = 1.0, 0.0
            first, last = max(0, math.floor(plo)), min(width - 1, math.ceil(phi))
            if first > last:
                continue
            full_first, full_last = math.ceil(lo), math.floor(hi)
            # the picture's (half size) coordinates along the row: u0 + du * x, v0 + dv * x
            ry = y - cy
            u0 = pw / 2 - 0.5 + (cos * (-cx) + sin * ry) * k
            v0 = ph / 2 - 0.5 + (-sin * (-cx) + cos * ry) * k
            row = y * width * 3
            for x in range(first, last + 1):
                u, v = u0 + du * x, v0 + dv * x
                iu, iv = int(math.floor(u)), int(math.floor(v))
                fu, fv = u - iu, v - iv
                iu0, iu1 = min(max(iu, 0), pw - 1), min(max(iu + 1, 0), pw - 1)
                iv0, iv1 = min(max(iv, 0), ph - 1), min(max(iv + 1, 0), ph - 1)
                a, b = (iv0 * pw + iu0) * 3, (iv0 * pw + iu1) * 3
                c, d = (iv1 * pw + iu0) * 3, (iv1 * pw + iu1) * 3
                w00, w01, w10, w11 = (1 - fu) * (1 - fv), fu * (1 - fv), (1 - fu) * fv, fu * fv
                o = row + 3 * x
                if full_first <= x <= full_last:
                    cover = 1.0
                else:
                    cover = min(1.0, max(0.0, min(A * x + B * y + C for A, B, C in edges) + 0.5))
                for ch in range(3):
                    value = src[a + ch] * w00 + src[b + ch] * w01 + src[c + ch] * w10 + src[d + ch] * w11
                    if cover < 1.0:
                        value = value * cover + GROUND[ch] * (1 - cover)
                    rgb[o + ch] = int(value + 0.5)
    return rgb


def screen_rgba(rgb, width, height):
    """The grid's RGB rows as stored, as RGBA from the top down (as a PNG and bc3_picture take it)."""
    out = bytearray(width * height * 4)
    for y in range(height):
        line = rgb[(height - 1 - y) * width * 3:(height - y) * width * 3]
        row = bytearray(width * 4)
        row[0::4], row[1::4], row[2::4] = line[0::3], line[1::3], line[2::3]
        row[3::4] = b'\xff' * width
        out[y * width * 4:(y + 1) * width * 4] = row
    return bytes(out)


def grid_texture(template, slot, rgb):
    """Wumpa Cup's grid texture with the grid's pixels, its source name's label made the slot's."""
    width, height, at, size, levels = season_art.image(template)
    pixels = track_content.bc3_picture(width, height, screen_rgba(rgb, width, height))
    if len(pixels) != size or levels != 1:
        raise ValueError('unexpected Cup picture format')
    texture = template[:at] + pixels + template[at + size:]
    return season_art.with_strings_renamed(texture, GRID_LABEL, f'octrcup{slot:x}')


# --- the materials and the handles ----------------------------------------------------------------

def owned_range(g, material):
    """(start, end) of the bytes only the material uses: it and what it reaches that comes after it
    (its command streams, their memory, its object set, its texture); the shared sampler and shader
    constants before it are left out. Nothing outside may point inside but to the material."""
    starts = sorted(g.typed)
    import bisect

    def extent(off):
        if off in g.typed:
            return off + g.size(off)
        i = bisect.bisect_right(starts, off)
        return starts[i] if i < len(starts) else len(g.data)

    end, todo, seen = extent(material), [material], set()
    while todo:
        o = todo.pop()
        if o in seen:
            continue
        seen.add(o)
        stop = extent(o)
        end = max(end, stop)
        for tag, site in g.sites_in(o, stop - o):
            if tag in ('ROFS', 'RPID'):
                ref = g.ref(site)
                if ref > material and ref not in seen:
                    todo.append(ref)
    for tag in ('ROFS', 'RPID'):
        for site in g.sites.get(tag, []):
            if not material <= site < end and material < g.ref(site) < end:
                raise ValueError(f'{TEMPLATE_MATERIAL} shares its parts')
    for o in starts:
        if material <= o < end and o not in seen:
            raise ValueError(f'unexpected object in {TEMPLATE_MATERIAL}')
    return material, end


def copy_range(g, start, end):
    """The bytes start..end added at the end with their fixups (references inside moved along): the
    distance moved, a multiple of 16 (the alignment stays)."""
    while (len(g.data) - start) % 16:
        g.data.append(0)
    delta = g.append(bytes(g.data[start:end]), 1) - start
    for tag, off in list(g.sites_in(start, end - start)) + [('RVTB', o) for o in g.sites['RVTB'] if start <= o < end]:
        at = off + delta
        if tag in ('ROFS', 'RPID'):
            value = g.u64(off)
            if start <= value & MASK < end:
                g.set_u64(at, (value & ~MASK) | ((value & MASK) + delta))
        g.add_site(tag, at)
    return delta


def with_materials(blob, slots):
    """cupselect_materials.igz with LevelImage_OCTRCustom<slot> for each slot: copies of
    LevelImage_WumpaCup showing that slot's texture (a named export, and its texture a dependency)."""
    g = File(blob)
    template = export(g, TEMPLATE_MATERIAL)
    start, end = owned_range(g, template)
    names = {name for name, _o in g.roots()[2]}
    old_image = material_image(g, template)
    materials = []
    for slot in slots:
        if material_name(slot) in names:
            raise ValueError(f'{material_name(slot)} is there already')
        delta = copy_range(g, start, end)
        moved = [site + delta for tag, site in g.sites_in(start, end - start) if tag == 'RHND']
        images = [site for site in moved if g.handle(g.u32(site)) == ('image', old_image)]
        if len(images) != 1:
            raise ValueError(f'{TEMPLATE_MATERIAL} has {len(images)} textures')
        g.set_u32(images[0], g.handle_of('image', image_name(slot), True))
        materials.append((template + delta, material_name(slot)))
        g.depends += [image_name(slot), f'textures:/{image_name(slot)}.igz']
    root, name_list, _pairs = g.roots()
    g.grow(root, [o for o, _n in materials])
    g.grow(name_list, [n for _o, n in materials], size=16)
    return g.build()


def with_handles(blob, slots):
    """systemData.igz with the Cup list's capacity grown by SLOTS: past its count, slot i's entry is a
    copy of Wumpa's Cup (its _refName OCTRCustom<i>) whose picture is LevelImage_OCTRCustom<i>."""
    g = File(blob)
    system = g.find('CSystemData')
    cups = g.ref(system + CUP_LIST)
    if g.typed.get(cups) != 'COctaneCupSelectDataListList':
        raise ValueError('no Cup list in systemData.igz')
    count, capacity = g.u32(cups + 0xC), g.u32(cups + 0x10)
    if count != capacity:
        raise ValueError('the Cup list has room already (made twice?)')
    entries = g.items(cups)
    template = next((c for c in entries if (c + CUP_REF_NAME) in g.sites['RSTT']
                     and g.string_at(c + CUP_REF_NAME) == TEMPLATE_CUP), None)
    if template is None or g.typed[template] != 'COctaneCupSelectDataList':
        raise ValueError(f'no {TEMPLATE_CUP} in systemData.igz')
    size = g.size(template)
    if ('RHND', template + CUP_PICTURE) not in set(g.sites_in(template + CUP_PICTURE, 8)):
        raise ValueError('unexpected Cup layout (no picture handle)')
    tail = [0] * SLOTS
    for slot in slots:
        delta = copy_range(g, template, template + size)
        copy = template + delta
        g.set_u64(copy + CUP_REF_NAME, g.string_index(f'OCTRCustom{slot}'))
        g.set_u32(copy + CUP_PICTURE, g.handle_of(material_name(slot), NAMESPACE, True))
        tail[slot] = copy
    while len(g.data) % 8:
        g.data.append(0)
    array = g.append(b''.join(struct.pack('<Q', o) for o in entries + tail))
    for i, o in enumerate(entries + tail):
        if o:
            g.add_site('ROFS', array + 8 * i)
    total = count + SLOTS
    g.set_u32(cups + 0x10, total)
    g.set_u64(cups + 0x18, (g.u64(cups + 0x18) & ~0xFFFFFFFF) | 8 * total)
    g.set_u64(cups + 0x20, (g.u64(cups + 0x20) & ~MASK) | array)
    return g.build()


# --- launch -----------------------------------------------------------------------------------------

def script_digest():
    here = Path(__file__).resolve().parent
    h = hashlib.sha256()
    for name in ('custom_cup_art.py', 'track_content.py', 'season_art.py', 'racer_registry.py', 'igz_file.py'):
        h.update((here / name).read_bytes())
    return h.hexdigest()


def build_slot(slot, cup, sources, template, code, folder):
    """slot's texture file (made again only when its Cup's pictures or this code change)."""
    _name, tracks = cup
    h = hashlib.sha256(f'{code}|{slot}'.encode())
    h.update(hashlib.sha256(template).digest())
    for track in tracks:
        kind, value = sources.get(zone_of(track), (None, None))
        h.update(f'|{zone_of(track)}:{kind}:'.encode())
        if kind == 'texture':
            h.update(hashlib.sha256(value).digest())
        elif kind == 'png':
            h.update(hashlib.sha256(Path(value).read_bytes()).digest())
    target = folder / f'octrcustom{slot}-{h.hexdigest()[:16]}.igz'
    if target.is_file():
        return target, False
    pictures = []
    for track in tracks:
        kind, value = sources.get(zone_of(track), (None, None))
        try:
            pictures.append(Picture.from_texture(value) if kind == 'texture' else
                            Picture.from_png(value) if kind == 'png' else None)
        except (OSError, ValueError, KeyError, IndexError, struct.error) as error:
            say(f'{zone_of(track)}: {error}')
            pictures.append(None)
    width, height = season_art.image(template)[:2]
    texture = grid_texture(template, slot, compose(pictures, width, height))
    temporary = target.with_suffix('.tmp')
    temporary.write_bytes(texture)
    temporary.replace(target)
    return target, True


def prepare(game, out, cups_file, log=print):
    """([slot], [(guest relative path, texture file)], slots file or None): the picture of each Cup
    saved in cups_file (the first SLOTS), its texture built or kept. No saved Cups: nothing (and the
    old files go)."""
    folder = Path(out) / FOLDER
    from cache_cleanup import discard_files
    cups = read_cups(cups_file)[:SLOTS]
    if not cups:
        if folder.is_dir():
            discard_files(folder, [p for p in folder.iterdir() if p.is_file()], log)
        return [], [], None
    folder.mkdir(parents=True, exist_ok=True)
    templates = newest_files(game, {GRID})
    if GRID not in templates:
        raise ValueError("Wumpa Cup's picture is not in the archives")
    template = templates[GRID]
    sources = picture_sources(game, {zone_of(t) for _name, tracks in cups for t in tracks})
    code = script_digest()
    slots, files, made = [], [], 0
    for slot, cup in enumerate(cups):
        try:
            path, new = build_slot(slot, cup, sources, template, code, folder)
        except (OSError, ValueError, KeyError, IndexError, struct.error) as error:
            say(f'{cup[0]}: {error}')
            continue
        slots.append(slot)
        files.append((texture_path(slot), path))
        made += new
    lines = ''.join(f'{slot}|{cups[slot][0]}|' + '|'.join(cups[slot][1]) + '\n' for slot in slots)
    slots_file = folder / 'slots.txt'
    if not slots_file.is_file() or slots_file.read_text(encoding='utf-8') != lines:
        slots_file.write_text(lines, encoding='utf-8')
    # by name: some Pythons spell a listed path with other separators than a joined one
    keep = {Path(p).name for _r, p in files} | {slots_file.name}
    discard_files(folder, [p for p in folder.iterdir() if p.is_file() and p.name not in keep
                           and p.suffix not in ('.bbpatch', '.json')], log)
    say(f'{len(slots)} Cup(s), {made} made now' if made else f'{len(slots)} Cup(s)')
    return slots, files, slots_file


def content_files(files):
    """BB_CONTENT_FILES entries ('relative=host') for the textures."""
    return [f'{relative}={Path(host).resolve()}' for relative, host in files if '|' not in f'{relative}{host}']


def with_cups(game, out, slots, archives, log=print):
    """BB_ARCHIVE_PATCHES ('|'-separated patch files) with the slots' materials and handles in every
    copy of cupselect_materials.igz and systemData.igz the game loads (update2.pak's, a mod's update
    archive's), over what the game reads there now. Made after the item rules: the server's raw writes
    are made for the game's own systemData.igz (its SHA-256), which this changes."""
    from archive_reader import Archive
    from cache_cleanup import discard_files
    from item_rules import current, loaded_copies
    folder = Path(out) / FOLDER
    base = {archive_patch.read(p)[1]: Path(p) for p in archives.split('|') if p}
    made = {}
    if slots:
        code = script_digest()
        for name, path in loaded_copies(game).items():
            if not path.is_file():
                continue
            guest = f'/app0/archives/{name}'
            target = folder / (Path(name).stem.lower() + '.bbpatch')
            base_patch = base.get(guest)
            stamp = {'code': code, 'slots': list(slots),
                     'archive': [str(path), path.stat().st_size, path.stat().st_mtime_ns, path.stat().st_ctime_ns],
                     'base': hashlib.sha256(Path(base_patch).read_bytes()).hexdigest() if base_patch else None}
            stamp_file = target.with_suffix('.stamp.json')
            try:
                if json.loads(stamp_file.read_text(encoding='utf-8')) == stamp and target.is_file():
                    made[guest] = target
                    continue
            except (OSError, ValueError):
                pass
            archive = Archive(path)
            try:
                entries = {}
                for f in archive.files:
                    low = f['path'].lower()
                    if low == MATERIALS:
                        entries[f['index']] = with_materials(current(archive, path, f, base_patch), slots)
                    elif low == SYSTEM:
                        entries[f['index']] = with_handles(current(archive, path, f, base_patch), slots)
            finally:
                archive.data.close()
                archive._file.close()
            if not entries:
                continue
            folder.mkdir(parents=True, exist_ok=True)
            # override: base may replace these entries (another feature's, a mod's): this goes over it
            archive_patch.write_entries_patch(target, path, guest, entries, base_patch, override=set(entries))
            stamp_file.write_text(json.dumps(stamp), encoding='utf-8')
            made[guest] = target
            log(f'Custom Cup pictures: {len(slots)} in {name}')
    if folder.is_dir():
        active = {Path(p).name for p in made.values()}
        stale = [p for p in folder.glob('*.bbpatch') if p.name not in active]
        discard_files(folder, [*stale, *(p.with_suffix('.stamp.json') for p in stale)], log)
    base.update(made)
    return '|'.join(str(p) for p in base.values())


def write_preview(path, rgb, width=1288, height=1080):
    """A PNG of a grid as the screen shows it (for a look; never shipped)."""
    from button_prompts import write_png
    write_png(path, width, height, screen_rgba(rgb, width, height))


def main():
    p = argparse.ArgumentParser(description='The custom Cups\' pictures for the Cup screen.')
    p.add_argument('game', type=Path)
    p.add_argument('--out', required=True, type=Path)
    p.add_argument('--cups', required=True, type=Path, help='custom_cups.txt')
    p.add_argument('--preview', type=Path, help='also write this PNG of one Cup\'s grid')
    p.add_argument('--slot', type=int, default=0)
    p.add_argument('--archive-patches', help="run.sh: BB_ARCHIVE_PATCHES so far; prints the launch's "
                                             'BB_CONTENT_FILES (to add), BB_CUSTOM_CUP_ART and BB_ARCHIVE_PATCHES')
    a = p.parse_args()
    if a.archive_patches is not None:
        # As run.py: the textures, then the materials and handles over the archive patches so far.
        # Nothing printed on an error: each Cup then shows its first track.
        try:
            slots, files, slots_file = prepare(a.game, a.out, a.cups, log=lambda m: print(m, file=sys.stderr))
            patches = with_cups(a.game, a.out, slots, a.archive_patches,
                                log=lambda m: print(m, file=sys.stderr)) if slots else a.archive_patches
        except (OSError, ValueError, KeyError, IndexError, struct.error) as error:
            print(f'Custom Cup pictures: {error}; each shows its first track', file=sys.stderr)
            return
        if slots:
            print('BB_CONTENT_FILES=' + '|'.join(content_files(files)))
            print(f'BB_CUSTOM_CUP_ART={slots_file.resolve()}')
            print(f'BB_ARCHIVE_PATCHES={patches}')
        return
    slots, files, slots_file = prepare(a.game, a.out, a.cups)
    for relative, host in files:
        print(f'{relative}={host}')
    if a.preview:
        cups = read_cups(a.cups)
        tracks = cups[a.slot][1]
        sources = picture_sources(a.game, {zone_of(t) for t in tracks})
        pictures = []
        for t in tracks:
            kind, value = sources.get(zone_of(t), (None, None))
            pictures.append(Picture.from_texture(value) if kind == 'texture' else
                            Picture.from_png(value) if kind == 'png' else None)
        write_preview(a.preview, compose(pictures))


if __name__ == '__main__':
    main()
