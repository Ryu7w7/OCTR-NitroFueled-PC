#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""More country flags among the game's kart stickers (tools/builtin_pack.py): added after the game's own, none replaced.

A flag sticker of the game (USA/EU 1.21) is:
  - a CKartCustomizationSticker of systemData named Sticker_Flag_<Country>: +0x10 its English name, +0x58 the handle of
    its icon (KartSticker_Flag<Country> in CustomizationIcons_materials), +0x70 the handle of its material (named as the
    sticker, in Sticker_Flag_Gp01_<Country>_materials), in SystemData_kartCustomizationGlobalData_stickers. A kart's
    sticker is its place in that list, in the save and online too: a new one goes last, so no other changes. A game
    without it shows no sticker on that kart (0xe76470 checks the place);
  - its name in each language: systemData_<language>.lng;
  - its icon: a material of CustomizationIcons_materials and a texture of 148x148 (BC3);
  - its material and texture (128x128 BC3, six levels), which the game finds by packages/generated/materialDirectory/
    Actors/Octane/Vehicles/Stickers_pkg.igz: an igStreamingChunkInfo (+0x28 the count, +0x38 its [kind, path] names).
A new flag is a copy of one of the game's with the same shape and other colours. Peru's (the civil flag: red, white and
red) is France's with its blue band red.
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))

import pit_stop  # noqa: E402
import racer_registry as rr  # noqa: E402
import season_art  # noqa: E402
import skin_portraits  # noqa: E402
from lobby_card import renamed  # noqa: E402
from racer_registry import Copier, File  # noqa: E402

ICONS = 'materialinstances/UI/CustomizationIcons_materials.igz'
PACKAGE = 'packages/generated/materialDirectory/Actors/Octane/Vehicles/Stickers_pkg.igz'
MATERIAL = 'materialinstances/Actors/Octane/Vehicles/Stickers/Sticker_Flag_Gp01_{}_materials.igz'
TEXTURE = 'textures/ColorMap,textures@!actors!Octane!Vehicles!Stickers!Stickers_FlagsOfTheWorld_GP01_{}`tga,111.igz'
ICON = 'textures/GuiStandard_diffuse,textures@!ui!Octane!Customization!Icons!octane_ui_custo_ico_kart_sticker_{}`tga,101.igz'
STICKERS = 'SystemData_kartCustomizationGlobalData_stickers'
# country: the flag it is a copy of and its icon's number, the new icon's (as long), the band's colour -> the new one
# (the game's red, as on the flag's other band) and the name in each language of the game (English for the rest)
FLAGS = {
    'Peru': {'of': 'France', 'icon': '133', 'new_icon': 'per', 'colours': ('blue', 'red'),
             'names': {'es': 'Perú', 'mx': 'Perú', 'fr': 'Pérou', 'it': 'Perù', 'ar': 'بيرو'}},
}


def blue_to_red(rgba):
    """the picture with its blue band in the red of its red one. A pixel of the band's edge is a mix of the blue with
    white or the outline's black, which have as much blue as red: their difference tells how much of the band it has"""
    pixels = [rgba[i:i + 4] for i in range(0, len(rgba), 4)]
    def band(tint):
        """the band's own colour: the middle one of its pixels (the strongest tint is a compression artefact)"""
        solid = sorted((tint(p) for p in pixels if p[3] == 255), reverse=True)
        strong = [p for p in pixels if p[3] == 255 and tint(p) > 0.75 * solid[0]] if solid and solid[0] >= 100 else []
        if not strong:
            raise ValueError('not a flag with a blue and a red band')
        return [sorted(p[k] for p in strong)[len(strong) // 2] for k in range(3)]

    blue, red = band(lambda p: p[2] - p[0]), band(lambda p: p[0] - p[2])
    out = bytearray()
    for p in pixels:
        part = max(0.0, min(1.0, (p[2] - p[0]) / (blue[2] - blue[0])))
        out += bytes(max(0, min(255, round(p[k] + part * (red[k] - blue[k])))) for k in range(3)) + p[3:4]
    return bytes(out)


def halved(w, h, rgba):
    """the next level of a picture (its colours weighted by their opacity)"""
    out = bytearray()
    for y in range(0, h, 2):
        for x in range(0, w, 2):
            four = [rgba[((y + j) * w + x + i) * 4:][:4] for j in (0, 1) for i in (0, 1)]
            alpha = sum(p[3] for p in four)
            out += bytes(round(sum(p[k] * p[3] for p in four) / alpha) if alpha else round(sum(p[k] for p in four) / 4)
                         for k in range(3)) + bytes([round(alpha / 4)])
    return bytes(out)


def recoloured(texture):
    """a BC3 texture with its blue band red, every level of it"""
    w, h, at, size, levels = season_art.image(texture)
    _w, _h, rgba = pit_stop.decode(texture)
    rgba, data = blue_to_red(rgba), b''
    for level in range(levels):
        if level:
            rgba = halved(w, h, rgba)
            w, h = w // 2, h // 2
        data += skin_portraits.bc3(w, h, rgba)
    if len(data) != size:
        raise ValueError(f'{len(data)} bytes of picture for {size}')
    return texture[:at] + data + texture[at + size:]


def one(f, name, kind=None):
    found = [o for n, o in f.roots()[2] if n == name and kind in (None, f.typed[o])]
    if len(found) != 1:
        raise ValueError(f'{name}: {len(found)} in the file')
    return found[0]


def add_named(f, name, new):
    root, names, _ = f.roots()
    f.grow(root, [new])
    f.grow(names, [name], 16)


def sticker(system, country, of):
    """systemData with the flag's sticker, after all the others"""
    f = File(system)
    old, name = one(f, f'Sticker_Flag_{of}', 'CKartCustomizationSticker'), f'Sticker_Flag_{country}'
    if any(n == name for n, _o in f.roots()[2]):
        raise ValueError(f'{name}: in the file already')
    group = f.ref(old + 0x80)
    c = Copier(f, f)
    c.names = {}
    c.copies[group] = group         # the flags' group: the same one
    new = c.object(old)
    f.set_u32(new + 8, 2)
    f.set_u64(new + 0x10, f.string_index(country))
    f.set_u32(new + 0x58, f.handle_of(f'KartSticker_Flag{country}', 'CustomizationIcons_materials', True))
    f.set_u32(new + 0x70, f.handle_of(name, f'Sticker_Flag_Gp01_{country}_materials', True))
    f.set_u32(group + 8, f.u32(group + 8) + 1)
    f.grow(one(f, STICKERS, 'CKartCustomizationStickerList'), [new])
    add_named(f, name, new)
    return f.build()


def text(lng, country, of, word):
    """a systemData_<language>.lng with the flag's name"""
    f = File(lng)
    texts = f.find('igLocalizedStringDataList')
    old = [o for o in f.items(texts) if f.handle(f.u32(o + 0x18))[0] == f'Sticker_Flag_{of}']
    if len(old) != 1:
        raise ValueError(f'Sticker_Flag_{of}: {len(old)} texts')
    c = Copier(f, f)
    c.names = {}
    new = c.object(old[0])
    strings = [s for tag, s in f.sites_in(new, f.size(new)) if tag == 'RSTT']
    if len(strings) != 1:
        raise ValueError('not a text as in 1.21')
    f.set_u64(strings[0], f.string_index(word))
    f.set_u32(new + 0x18, f.handle_of(f'Sticker_Flag_{country}', f.handle(f.u32(old[0] + 0x18))[1],
                                      bool(f.u32(old[0] + 0x18) & rr.NAMED)))
    f.grow(texts, [new])
    return f.build()


def package(data, paths):
    """Stickers_pkg with more files: {path: its kind}"""
    f = File(data)
    info = f.find('igStreamingChunkInfo')
    count, at = f.u64(info + 0x28), f.ref(info + 0x38)
    size = f.u64(info + 0x30) & 0xFFFFFFFF
    names = [s for tag, s in f.sites_in(at, size) if tag == 'RSTT']
    if size != 16 * count or len(names) != 2 * count:
        raise ValueError('not a package list as in 1.21')
    block = f.append(bytes(f.data[at:at + size]))
    for s in names:
        f.add_site('RSTT', block + s - at)
    for path, kind in paths.items():
        for word in (kind, path.lower()):
            f.add_site('RSTT', f.append(struct.pack('<Q', f.string_index(word)), 1))
    count += len(paths)
    f.set_u64(info + 0x28, count)
    f.set_u64(info + 0x30, (f.u64(info + 0x30) & ~0xFFFFFFFF) | 16 * count)
    f.set_u64(info + 0x38, block)
    return f.build()


def apply(own, reg, add_materials, package_data=None, log=print):
    """the flags put in the registration reg {logical path: bytes} (systemData, its texts, the icons' materials and the
    flags' own files); returns Stickers_pkg, an entry of the game's to replace.
    own {path: bytes}: the game's newest entries; add_materials: builtin_pack.add_materials"""
    own = {p.lower(): d for p, d in own.items()}
    pkg = package_data or own[PACKAGE.lower()]
    for country, flag in FLAGS.items():
        of, number = flag['of'], flag['icon']
        reg[rr.SYSTEM] = sticker(reg[rr.SYSTEM], country, of)
        for path in [p for p in reg if rr.LANGUAGE.match(p)]:
            language = path.split('_')[-1][:-4]
            reg[path] = text(reg[path], country, of, flag['names'].get(language, country))
        new = {TEXTURE.format(country): season_art.with_strings_renamed(
                   recoloured(own[TEXTURE.format(of).lower()]), f'GP01_{of}', f'GP01_{country}'),
               ICON.format(flag['new_icon']): season_art.with_strings_renamed(
                   recoloured(own[ICON.format(number).lower()]), f'kart_sticker_{number}`', f'kart_sticker_{flag["new_icon"]}`')}
        swap = (f'GP01_{of}`tga', f'GP01_{country}`tga')
        source = own[MATERIAL.format(of).lower()]
        exact = {f'Sticker_Flag_{of}': f'Sticker_Flag_{country}'}
        exact |= {s: s.replace(*swap) for s in [*File(source).strings, *File(source).depends] if swap[0] in s}
        new[MATERIAL.format(country)] = renamed(source, exact)[1]
        icons = File(reg[ICONS])
        swap = (f'kart_sticker_{number}`tga', f'kart_sticker_{flag["new_icon"]}`tga')
        exact = {f'KartSticker_Flag{of}': f'KartSticker_Flag{country}'}
        exact |= {s: s.replace(*swap) for s in [*icons.strings, *icons.depends] if swap[0] in s}
        reg[ICONS] = add_materials(reg[ICONS], renamed(reg[ICONS], exact)[1], log)
        for path, data in new.items():
            if path in reg or path.lower() in own:
                raise ValueError(f'{path}: there already')
            reg[path] = data
        pkg = package(pkg, {TEXTURE.format(country): 'texture', MATERIAL.format(country): 'material_instances'})
        log(f'flag: {country}, after the game\'s stickers')
    return pkg
