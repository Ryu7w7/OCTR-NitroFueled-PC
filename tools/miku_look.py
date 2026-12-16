#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The look of Miku's own invincibility mask (tools/miku_mask.py): her emblem in 3D (tools/miku_emblem.py) in the place
of Aku Aku's face, with a blue trail, glow and light, and her own icon on the HUD. Everything here is a new file or a
new entry: the game's masks keep theirs.

Aku Aku's look (USA/EU 1.21, permanent.pak): the effects vfx/CTR/share/ctr_pwrup_aku_aku* (the mask, under water too;
_sub_a its model and trail, _sub_b its light, _sub_c its glow) draw models/VFX/Crash/FXM_AkuAku_static.igz, whose
materials AkuAku_materials,FXM_AkuAku_static,3 have the textures AkuAku_C (colour) and AkuAku_E (glow). Hers are copies
with names as long (RENAMED): the files are renamed byte by byte and nothing in them moves.
  - The model has two meshes, the face (1258 vertices, 1310 triangles) and the feathers. A vertex is 60 bytes: position
    (3 floats), normal (3 floats), texture coordinates (2 halves), bone weights (4 bytes), bones (4 u32), tangent
    (3 floats). The emblem goes in the face's buffers; the triangles left over are empty, as all the feathers'.
  - The effects' colours: igVfxColorOperator +0x20 (r, g, b), igVfxColorCurve*Operator +0x70, +0xb0, +0xf0 (each
    channel's value at the start of its 4 stretches) and +0x10 after each (what it changes in each).
The game finds the files by packages/generated/packageXmls/permanent_pkg.igz, the list of what it loads at start (package()).
"""
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))

import miku_emblem  # noqa: E402
import season_art  # noqa: E402
import pit_stop  # noqa: E402
import skin_portraits  # noqa: E402
from extra_flags import halved  # noqa: E402
from graphics_tab import Archive  # noqa: E402
from lobby_card import fnv, renamed  # noqa: E402
from racer_registry import File  # noqa: E402

RENAMED = (('ctr_pwrup_aku_aku', 'ctr_pwrup_mik_aku'), ('FXM_AkuAku_static', 'FXM_MikAku_static'),
           ('AkuAku_materials', 'MikAku_materials'), ('AkuAku_C`', 'MikAku_C`'), ('AkuAku_E`', 'MikAku_E`'),
           ('fxt_rand_bolted_trail', 'fxt_miku_bolted_trail'))
EFFECT = 'vfx/CTR/share/ctr_pwrup_aku_aku{}.igz'
EFFECTS = ('_sub_c', '_sub_a', '', '_sub_b', '_with_underwater_sub_a', '_with_underwater')
MODEL = 'models/VFX/Crash/FXM_AkuAku_static.igz'
MATERIAL = 'materialinstances/AkuAku_materials,FXM_AkuAku_static,3.igz'
COLOUR = 'textures/ColorMap,textures@!actors!Crash1!NPC!AkuAku!AkuAku_C`png,111.igz'
GLOW = 'textures/ColorMapHalfRes,textures@!actors!Crash1!NPC!AkuAku!AkuAku_E`png,111.igz'
# the trail's pictures (a rainbow, which other effects use too): hers are copies in light blue
TRAILS = tuple(f'textures/ColorMap,textures@!VFX!CTR!fxt_rand_bolted_trail{n}`tga,111.igz' for n in ('', '_02'))
LIGHT_BLUE, DEEP_BLUE = (170, 235, 255), (40, 165, 255)
# the glints that the mask scatters (its _sub_c, a sprite per particle) are stars on hers, twice as big: one of the
# pictures the game loads at start, with see-through edges as the glint's (the white stars have a black square)
GLINT = 'ColorMap,textures@!VFX!Flares!FXT_LensFlare_V2`tga,111'
STAR = 'ColorMap,textures@!VFX!Flares!fxt_star_blur_sharp_01`png,111'
STAR_SIZE = 2.0
# ... and the same star painted on her trail's picture, which the trail draws along its length: (x, y, size) in it
TRAIL_STARS = ((96, 30, 70), (150, 95, 56), (110, 150, 80), (156, 205, 50), (100, 230, 40))
STAR_COLOUR = (235, 250, 255)
# the emblem is smooth: no wood grain
WOOD = 'NormalMap,textures@!actors!Crash1!NPC!AkuAku!AkuAku_N`png,111'
SMOOTH = 'NormalMap,textures@!default_n`png,111'
PACKAGE = 'packages/generated/packageXmls/permanent_pkg.igz'
KINDS = {'vfx': 'effect', 'models': 'model', 'materialinstances': 'material_instances', 'textures': 'texture',
         'sound_samples': 'sound_sample'}
ICON = 'textures/GuiStandard_diffuse,textures@!ui!Octane!PowerUps!ico_powerups_mask_{}`tga,101.igz'
ICONS = 'ui/materialInstances/GuiSharedAssets/juice_Octane_PowerUp_materials.igz'
ICON_MATERIAL = 'ico_powerups_mask_{}_tga_material'
VERTEX = struct.Struct('<3f3f2e4B4I3f')
# the trail's and the glow's new colour for an old one (rows: red, green, blue): its lights in blues
TO_BLUE = ((0.04, 0.08, 0.02), (0.22, 0.34, 0.06), (0.52, 0.28, 0.20))


def mine(text):
    for old, new in RENAMED:
        text = text.replace(old, new)
    return text


def renamed_hashes(blob):
    """{hash: its new one} of every name in the file that RENAMED changes: the game finds a file's objects by the hashes
    of their names, kept beside the names (until 1.5.2 hers had the old ones, and no effect of hers was ever found)"""
    names = {EFFECT.rsplit('/', 1)[1][:-4].format(e) for e in EFFECTS}
    for old, _new in RENAMED:
        names |= {m.decode() for m in re.findall(rb'[ -~]*' + re.escape(old.encode()) + rb'[ -~]*', blob)}
    return {fnv(n, lower): fnv(mine(n), lower) for n in names for lower in (True, False)}


def renamed_file(blob):
    """the file with RENAMED's names, and their hashes: in its objects and in its EXID table"""
    out = bytearray(blob)
    for old, new in RENAMED:
        if len(old) != len(new):
            raise ValueError('a new name is as long as the old one')
        out = out.replace(old.encode(), new.encode())
    hashes = renamed_hashes(blob)
    sections, _fixups = season_art._sections_and_fixups(blob)

    def rehash(start, length):
        for at in range(start, start + length - 3, 4):
            value, = struct.unpack_from('<I', blob, at)
            if value in hashes:
                struct.pack_into('<I', out, at, hashes[value])
    rehash(*sections[1][:2])                                # the objects; the meshes and the pictures are in others
    at = sections[0][0]
    for _ in range(struct.unpack_from('<5I', blob, 0)[4]):
        tag, count, length, start = struct.unpack_from('<4sIII', blob, at)
        if tag == b'EXID':
            rehash(at + start, 8 * count)
        at += length
    return bytes(out)


def blue(rgb):
    return [sum(k * c for k, c in zip(row, rgb)) for row in TO_BLUE]


def effect(blob, under_water):
    """an effect with her names and blue colours; the bubbles of the ones under water keep theirs"""
    f = File(renamed_file(blob))
    for o, kind in list(f.typed.items()):
        if kind.startswith('igVfxColorCurve') and kind.endswith('Operator'):
            for first in (0x70, 0x80):                          # the values, then their changes
                for i in range(4):
                    at = [o + first + 0x40 * channel + 4 * i for channel in range(3)]
                    for a, v in zip(at, blue([struct.unpack_from('<f', f.data, a)[0] for a in at])):
                        struct.pack_into('<f', f.data, a, v)
        elif kind == 'igVfxColorOperator' and not under_water:
            struct.pack_into('<3f', f.data, o + 0x20, 0.08, 0.42, 1.0)
    return f.build()


def buffers(blob):
    """[(place of the vertices, their count, place of the indices, their count)] of the model's meshes"""
    sections, fixups = season_art._sections_and_fixups(blob)
    types = season_art._strings(*fixups['TMET'])

    def at(encoded):
        return sections[1 + (encoded >> 27)][0] + (encoded & 0x7FFFFFF)
    found = {'igVertexBuffer': [], 'igIndexBuffer': []}
    for offset in season_art._offsets(*fixups['RVTB']):
        o = at(offset)
        kind = types[struct.unpack_from('<Q', blob, o)[0]]
        if kind in found:
            count, = struct.unpack_from('<I', blob, o + 0x0C)
            size, = struct.unpack_from('<I', blob, o + 0x20)
            data, = struct.unpack_from('<Q', blob, o + 0x28)
            if size != count * (VERTEX.size if kind == 'igVertexBuffer' else 2):
                raise ValueError('not a mesh as in 1.21')
            found[kind].append((o, at(data & 0xFFFFFFFF), count))
    vertices, indices = (sorted(found[k]) for k in ('igVertexBuffer', 'igIndexBuffer'))
    if len(vertices) != 2 or len(indices) != 2:
        raise ValueError('not the mask of 1.21')
    return [(v[1], v[2], i[1], i[2]) for v, i in zip(vertices, indices)]


def boxes(blob):
    """the places of the boxes the model and its meshes are within (+0x20 its low corner, +0x30 its high one)"""
    sections, fixups = season_art._sections_and_fixups(blob)
    types = season_art._strings(*fixups['TMET'])
    found = []
    for offset in season_art._offsets(*fixups['RVTB']):
        o = sections[1 + (offset >> 27)][0] + (offset & 0x7FFFFFF)
        if types[struct.unpack_from('<Q', blob, o)[0]] in ('igModelData', 'igModelDrawCallData'):
            found.append(o + 0x20)
    if len(found) != 3:
        raise ValueError('not the mask of 1.21')
    return found


def model(blob):
    """the mask's model with the emblem's mesh"""
    out = bytearray(renamed_file(blob))
    (v_at, v_count, i_at, i_count), feathers = buffers(blob)
    vertices, faces = miku_emblem.mesh()
    if len(vertices) > v_count or 3 * len(faces) > i_count:
        raise ValueError(f'{len(vertices)} vertices and {len(faces)} triangles do not fit')
    middle = vertices[0]
    for i in range(v_count):
        position, normal, uv, tangent = vertices[i] if i < len(vertices) else middle
        VERTEX.pack_into(out, v_at + VERTEX.size * i, *position, *normal, *uv, 255, 0, 0, 0, 1, 0, 0, 0, *tangent)
    flat = [i for face in faces for i in face]
    struct.pack_into(f'<{i_count}H', out, i_at, *flat, *([0] * (i_count - len(flat))))
    struct.pack_into(f'<{feathers[3]}H', out, feathers[2], *([0] * feathers[3]))
    low, high = [[f(v[0][k] for v in vertices) for k in range(3)] for f in (min, max)]
    for at in boxes(blob):
        struct.pack_into('<3f', out, at, *low)
        struct.pack_into('<3f', out, at + 0x10, *high)
    return bytes(out)


def bc1(width, height, rgb):
    """BC1 blocks in the PS4's 1D-thin tiling, rows from the bottom up, as skin_portraits.bc3"""
    full = skin_portraits.bc3(width, height, rgb.convert('RGBA').tobytes())
    return b''.join(full[i + 8:i + 16] for i in range(0, len(full), 16))


def textured(blob, picture):
    """a BC1 texture of the game's with another picture, every level of it"""
    w, h, at, size, levels = season_art.image(blob)
    data = b''.join(bc1(max(1, w >> i), max(1, h >> i), picture.resize((max(1, w >> i), max(1, h >> i)), 1))
                    for i in range(levels))
    if len(data) != size:
        raise ValueError(f'{len(data)} bytes of picture for {size}')
    return renamed_file(blob[:at] + data + blob[at + size:])


def starry(blob):
    """the glints' effect with stars for its pictures, twice as big"""
    exact = {GLINT: STAR, f'textures:/{GLINT}.igz': f'textures:/{STAR}.igz'}
    f = File(blob)
    if not set(exact) <= set(f.strings) | set(f.depends):
        raise ValueError('the glints are not as in 1.21')
    f = File(renamed(blob, exact)[1])
    size, = [o for o, t in f.typed.items() if t == 'igVfxSizeOperator']
    for at in range(size + 0x14, size + 0x20, 4):
        struct.pack_into('<f', f.data, at, STAR_SIZE * struct.unpack_from('<f', f.data, at)[0])
    return f.build()


def light_blue(rgb):
    """a colour of the rainbow as one of hers: its hue from light to deep blue, as bright as the rainbow at its
    brightest (its cyan is darker: a dark line across the trail otherwise); its white parts stay white"""
    top, low = max(rgb), min(rgb)
    if not top:
        return 0, 0, 0
    r, g, b = rgb
    hue = 0.0 if top == low else (((g - b) / (top - low)) % 6 if top == r else
                                  (b - r) / (top - low) + 2 if top == g else (r - g) / (top - low) + 4) / 6
    blue = [l + (d - l) * hue for l, d in zip(LIGHT_BLUE, DEEP_BLUE)]
    white = 1 - (top - low) / top
    return tuple(c + (255 - c) * white for c in blue)


def tinted(blob):
    """a BC3 texture's colours in light blue: every block's two colour ends (its tiling, levels and alpha stay)"""
    w, h, at, size, levels = season_art.image(blob)
    grids = [season_art.block_grid(max(1, w >> i), max(1, h >> i)) for i in range(levels)]
    if size != 16 * sum(a * b for a, b in grids):
        raise ValueError('not a BC3 texture')
    out = bytearray(blob)
    for block in range(at, at + size, 16):
        ends = struct.unpack_from('<HH', blob, block + 8)
        struct.pack_into('<HH', out, block + 8, *(season_art.to565(light_blue(season_art.rgb565(c))) for c in ends))
    return bytes(out)


def with_stars(blob, star):
    """her trail's picture: the rainbow in light blue with stars on it (star: the game's star texture), every level"""
    from PIL import Image
    w, h, at, size, levels = season_art.image(blob)
    _w, _h, rgba = pit_stop.decode(blob)
    pixels = bytearray(rgba)
    for i in range(0, len(pixels), 4):
        pixels[i:i + 3] = bytes(round(c) for c in light_blue(tuple(rgba[i:i + 3])))
    picture = Image.frombytes('RGBA', (w, h), bytes(pixels))
    sw, sh, star_rgba = pit_stop.decode(star)
    shape = Image.frombytes('RGBA', (sw, sh), star_rgba).convert('L')
    for x, y, side in TRAIL_STARS:
        glint = Image.new('RGBA', (side, side), (*STAR_COLOUR, 0))
        glint.putalpha(shape.resize((side, side)))
        picture.alpha_composite(glint, (x - side // 2, y - side // 2))
    level, data = picture.tobytes(), b''
    for i in range(levels):
        if i:
            level, w, h = halved(w, h, level), w // 2, h // 2
        data += skin_portraits.bc3(w, h, level)
    if len(data) != size:
        raise ValueError(f'{len(data)} bytes of picture for {size}')
    return blob[:at] + data + blob[at + size:]


def mask_files(game, icon_template, log=print):
    """{logical path: bytes} of her mask's new files. icon_template: the game's HUD icon of Aku Aku"""
    star = f'textures/{STAR}.igz'
    wanted = {p.lower(): p for p in (*(EFFECT.format(e) for e in EFFECTS), MODEL, MATERIAL, COLOUR, GLOW, *TRAILS, star)}
    archive, own = Archive(Path(game) / 'archives' / 'permanent.pak'), {}
    try:
        for i in range(len(archive.names)):
            path = archive.logical(i).lower()
            if path in wanted:
                own[wanted[path]] = archive.read(i)
    finally:
        archive.f.close()
    if len(own) != len(wanted):
        raise ValueError(f'{sorted(set(wanted.values()) - set(own))}: not in permanent.pak')
    colour, glow = miku_emblem.atlas()
    out = {COLOUR: textured(own[COLOUR], colour), GLOW: textured(own[GLOW], glow), MODEL: model(own[MODEL])}
    out[TRAILS[0]] = renamed_file(with_stars(own[TRAILS[0]], own.pop(star)))
    out |= {path: renamed_file(tinted(own[path])) for path in TRAILS[1:]}     # its glow, white: as it is
    material = renamed_file(own[MATERIAL])
    out[MATERIAL] = renamed(material, {WOOD: SMOOTH, f'textures:/{WOOD}.igz': f'textures:/{SMOOTH}.igz'})[1]
    for e in EFFECTS:
        out[EFFECT.format(e)] = effect(own[EFFECT.format(e)], 'underwater' in e)
    out[EFFECT.format('_sub_c')] = starry(out[EFFECT.format('_sub_c')])
    w, h, at, size, levels = season_art.image(icon_template)
    pixels = skin_portraits.bc3(w, h, miku_emblem.icon(w).tobytes())
    if levels != 1 or len(pixels) != size:
        raise ValueError('the HUD icon is not as in 1.21')
    files = {mine(path): data for path, data in out.items()}
    files[ICON.format('mik')] = season_art.with_strings_renamed(
        icon_template[:at] + pixels + icon_template[at + size:], 'powerups_mask_aku', 'powerups_mask_mik')
    log(f'Miku\'s mask: {len(files)} new files for its look')
    return files


def icon_materials(data, add_materials, log=print):
    """the HUD's power-up materials with her icon's, a copy of Aku Aku's"""
    f = File(data)
    swap = 'powerups_mask_aku`tga', 'powerups_mask_mik`tga'
    exact = {ICON_MATERIAL.format('aku'): ICON_MATERIAL.format('mik')}
    exact |= {s: s.replace(*swap) for s in [*f.strings, *f.depends] if swap[0] in s}
    return add_materials(data, renamed(data, exact)[1], log)


def package(data, paths):
    """the list of what the game loads at start, with her files: each sound sample just before its bank (as the game's
    are: a bank links its sounds to the samples loaded before it; until 1.5.4 hers came last, and her song never
    played), the rest at the end"""
    f = File(data)
    info = f.find('igStreamingChunkInfo')
    count, at = f.u64(info + 0x28), f.ref(info + 0x38)
    if (f.u64(info + 0x30) & 0xFFFFFFFF) != 16 * count:
        raise ValueError('not a package list as in 1.21')
    rows = [(f.strings[f.u64(at + 16 * i)], f.strings[f.u64(at + 16 * i + 8)]) for i in range(count)]
    new = [(KINDS[p.split('/')[0]], p.lower()) for p in paths]
    banks = {i: p.rsplit('/', 1)[1][:-4] for i, (k, p) in enumerate(rows) if k == 'sound_bank'}
    before = {}
    for kind, path in new:
        if kind == 'sound_sample':
            bank = path.split(',')[1]
            place = next((i for i, b in banks.items() if b == bank), None)
            if place is None:
                raise ValueError(f'{path}: its bank is not in the list')
            before.setdefault(place, []).append((kind, path))
    listed = [row for i, row in enumerate(rows) for row in [*before.get(i, []), row]]
    listed += [row for row in new if row[0] != 'sound_sample']
    block = f.append(b''.join(struct.pack('<QQ', f.string_index(k), f.string_index(p)) for k, p in listed))
    for i in range(2 * len(listed)):
        f.add_site('RSTT', block + 8 * i)
    f.set_u64(info + 0x28, len(listed))
    f.set_u64(info + 0x30, (f.u64(info + 0x30) & ~0xFFFFFFFF) | 16 * len(listed))
    f.set_u64(info + 0x38, block)
    return f.build()
