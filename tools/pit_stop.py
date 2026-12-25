#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The season's Pit Stop items (tools/gp_season.json "pit_stop"): kart paints and wheels sold for Wumpa coins.

gp_season.json "pit_stop": [{item, kind ("paint" or "wheels"), price, icon}]: item is the systemData object, icon the
end of the name of its customization icon texture (148x148, in the package's registration).

How the game's Pit Stop reads it (USA/EU 1.21, looseData/MarketplaceData.igz):
  - CMarketplaceData +0x70 is the list of CMarketplaceSku; a SKU's id is CMarketplaceData +0x18 (200000) + its place
    there, the id the server's catalog (data/ctr-skus.json) knows it by. The game picks the shop's items among them.
  - CMarketplaceSku: +0x18 handle of its CMarketplaceProduct (whose first item is the systemData object), +0x20 the
    currency (WumpaCoins), +0x28 the price, +0x78 the showcase preset, +0x80 the handle of the shop's picture, a
    material named X in namespace X_materials: the game loads materialInstances/UI/StreamingMaterials/X_materials.igz.
  - +0x10 is the SKU's category: the daily Pit Stop draws only from the categories of CMarketplaceData's category
    priorities (2..7, 11): 4 paints, 6 wheels. 10 (the karts' own paints and wheels, sold with them) is never drawn.
  - +0x3C/+0x40/+0x44/+0x48 its release date (year, month, day, hour UTC): the showcase weighs items by their age
    (itemShowcaseWeights timeWeights), the newest first.
A new SKU is a copy of one of the game's (SKU_TEMPLATES: the Cabrio's paint and wheels) with the category of the
Pit Stop's paints or wheels and the season's release date (gp_season.json "pit_stop_release", YYYY-MM-DD); its
picture a copy of Paint_HRE's material and texture (300x300 BC3) with the item's icon, scaled up and outlined.
(12/12: copies kept the Cabrio's category 10 and no date, and the Pit Stop never offered them.)
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'scripts'))
import season_art  # noqa: E402
from lobby_card import renamed  # noqa: E402

import skin_portraits  # noqa: E402

SKU_TEMPLATES = {'paint': 'B2_Cabrio_color_sku', 'wheels': 'B2_Cabrio_wheels_sku'}
SKUS, FIRST_SKU = 0x70, 0x18
SKU_PRODUCT, SKU_PRICE, SKU_PICTURE = 0x18, 0x28, 0x80
SKU_CATEGORY, SKU_RELEASE = 0x10, 0x3C
CATEGORY = {'paint': 4, 'wheels': 6}
RELEASE = '2026-12-01'    # when a season names no "pit_stop_release"
TEMPLATE_MATERIAL = 'materialinstances/UI/StreamingMaterials/Paint_HRE_materials.igz'
TEMPLATE_NAME = 'Paint_HRE'
TEMPLATE_ICON = 'octane_ui_pitstop_icons_paint_hre'
ICON_PATH = 'textures/GuiStandard_diffuse,textures@!ui!Octane!PitStop!Icons!{}`tga,101.igz'
MATERIAL_PATH = 'materialinstances/UI/StreamingMaterials/{}_materials.igz'
PREFIX = 'octr'           # icon names keep the template's length: octane_ui_pitstop_icons_octr00001
OUTLINE = 4               # px of dark outline at 300x300
MARGIN = 0.06             # of the size, around the picture


def picture(item):
    """the material (and its namespace + '_materials') of an item's shop picture"""
    return f'OCTR_{item}'


def icon_name(index):
    name = f'octane_ui_pitstop_icons_{PREFIX}{index + 1:05d}'
    assert len(name) == len(TEMPLATE_ICON)
    return name


def decode(blob):
    """(width, height, RGBA top row first) of a BC3 or BC1 texture"""
    w, h, at, size, levels = season_art.image(blob)
    across, down = season_art.block_grid(w, h)
    grids = [season_art.block_grid(max(1, w >> i), max(1, h >> i)) for i in range(levels)]
    bc1 = size == sum(a * b for a, b in grids) * 8
    data = blob[at:at + size]
    bs = 8 if bc1 else 16
    out = bytearray(w * h * 4)
    for by in range((h + 3) // 4):
        for bx in range((w + 3) // 4):
            at = season_art.tiled_index(bx, by, across) * bs
            blk = data[at:at + bs]
            if bc1:
                alpha, col = [255] * 16, blk
            else:
                a0, a1 = blk[0], blk[1]
                tbl = [a0, a1] + ([((7 - i) * a0 + i * a1) // 7 for i in range(1, 7)] if a0 > a1 else
                                  [((5 - i) * a0 + i * a1) // 5 for i in range(1, 5)] + [0, 255])
                bits = int.from_bytes(blk[2:8], 'little')
                alpha, col = [tbl[(bits >> (3 * i)) & 7] for i in range(16)], blk[8:16]
            c0, c1, idx = struct.unpack('<HHI', col)
            p0, p1 = season_art.rgb565(c0), season_art.rgb565(c1)
            if c0 > c1 or not bc1:
                pal = [p0, p1, tuple((2 * a + b) // 3 for a, b in zip(p0, p1)),
                       tuple((a + 2 * b) // 3 for a, b in zip(p0, p1))]
            else:
                pal = [p0, p1, tuple((a + b) // 2 for a, b in zip(p0, p1)), (0, 0, 0)]
            for i in range(16):
                x, y = bx * 4 + i % 4, by * 4 + i // 4
                if x < w and y < h:
                    r, g, b = pal[(idx >> (2 * i)) & 3]
                    o = ((h - 1 - y) * w + x) * 4
                    out[o:o + 4] = bytes((r, g, b, alpha[i] if not (bc1 and c0 <= c1 and (idx >> (2 * i)) & 3 == 3)
                                          else 0))
    return w, h, bytes(out)


def shop_picture(icon, size):
    """RGBA of an icon texture fitted into a size x size picture, centred, with a dark outline"""
    from PIL import Image, ImageFilter
    w, h, rgba = decode(icon)
    src = Image.frombytes('RGBA', (w, h), rgba)
    src = src.crop(src.getbbox() or (0, 0, w, h))
    room = size - 2 * round(size * MARGIN) - 2 * OUTLINE
    scale = room / max(src.width, src.height)
    pic = src.resize((max(1, round(src.width * scale)), max(1, round(src.height * scale))), Image.LANCZOS)
    canvas = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    canvas.paste(pic, ((size - pic.width) // 2, (size - pic.height) // 2), pic)
    ring = canvas.getchannel('A').point(lambda a: 255 if a >= 96 else 0).filter(ImageFilter.MaxFilter(2 * OUTLINE + 1))
    out = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    out.putalpha(ring)
    out.alpha_composite(canvas)
    return out.tobytes()


def files(own, reg, season, log=print):
    """{logical path: bytes}: each Pit Stop item's picture (material + texture). own: the game's entries
    (builtin_pack.game_entries), reg: the package's registration (where the items' icons are)"""
    lower = {p.lower(): p for p in own}
    material = own[lower[TEMPLATE_MATERIAL.lower()]][2]
    texture = own[lower[ICON_PATH.format(TEMPLATE_ICON).lower()]][2]
    w, h, at, size, levels = season_art.image(texture)
    out = {}
    for i, entry in enumerate(season.get('pit_stop', [])):
        hits = [p for p in reg if p.lower().startswith('textures/') and f'!{entry["icon"]}`' in p.lower()]
        if len(hits) != 1:
            raise ValueError(f'{entry["item"]}: icon {entry["icon"]} found {len(hits)} times')
        pixels = skin_portraits.bc3(w, h, shop_picture(reg[hits[0]], w))
        if levels != 1 or len(pixels) != size:
            raise ValueError('the template picture is not one 300x300 BC3 level')
        name = icon_name(i)
        blob = texture[:at] + pixels + texture[at + size:]
        out[ICON_PATH.format(name)] = season_art.with_strings_renamed(blob, TEMPLATE_ICON, name)
        _g, out[MATERIAL_PATH.format(picture(entry['item']))] = renamed(
            material, {TEMPLATE_NAME: picture(entry['item'])}, [(TEMPLATE_ICON, name)])
    log(f'Pit Stop: {len(out) // 2} pictures')
    return out


def release(season):
    """(year, month, day, hour) a season's Pit Stop items are released at: 15:00 UTC, the Pit Stop's daily change"""
    year, month, day = (int(v) for v in season.get('pit_stop_release', RELEASE).split('-'))
    return year, month, day, 15


def add_skus(f, season, ids, copier, next_product, log=print):
    """MarketplaceData (File f) with a product and a SKU per Pit Stop item: {sku id: (item, price, item id)}.
    copier(f) makes a Copier; next_product() a free product name."""
    root, names, entries = f.roots()
    named = dict(entries)
    md = f.find('CMarketplaceData')
    sku_list = f.ref(md + SKUS)
    first = f.u32(md + FIRST_SKU) + f.u32(sku_list + 0xC)
    template_product = next(o for n, o in entries if n.startswith('MarketplaceProducts_') and f.typed[o] == 'CMarketplaceProduct')
    products, product_names, skus, sku_names, out = [], [], [], [], {}
    for entry in season.get('pit_stop', []):
        item = entry['item']
        product = copier(f).object(template_product)
        f.set_u32(f.items(f.ref(product + 0x20))[0] + 0x10, f.handle_of(item, 'SystemData', True))
        pname = next_product()
        sku = copier(f).object(named[SKU_TEMPLATES[entry['kind']]])
        f.set_u32(sku + SKU_PRODUCT, f.handle_of(pname, 'MarketplaceData', True))
        f.set_u32(sku + SKU_PRICE, int(entry['price']))
        f.set_u32(sku + SKU_PICTURE, f.handle_of(picture(item), picture(item) + '_materials', True))
        f.set_u32(sku + SKU_CATEGORY, CATEGORY[entry['kind']])
        for i, value in enumerate(release(season)):
            f.set_u32(sku + SKU_RELEASE + 4 * i, value)
        out[first + len(skus)] = (item, int(entry['price']), ids[item])
        products.append(product)
        product_names.append(pname)
        skus.append(sku)
        sku_names.append(f'{picture(item)}_sku')
    if skus:
        f.grow(f.ref(md + 0x68), products)
        f.grow(sku_list, skus)
        f.grow(root, products + skus)
        f.grow(names, product_names + sku_names, size=16)
        log(f'Pit Stop: SKUs {first}..{first + len(skus) - 1}')
    return out
