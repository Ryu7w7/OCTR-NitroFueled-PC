#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The portraits of the content package's new skins, from the artists' pictures (tools/skin_art/).

The base package's new skins (Titans Coco, Angel Cortex, Sumo Papu Papu) each have two portrait materials in its
registration: "<racer>_<skin>Mn" (the skin's own, CDriverSkinData +0x58: the customization menus) and "<racer>_<skin>"
(the race HUD), with their textures octane_ui_hud_racerportrait_* (148x148 for the menus, 128x128 for the HUD) and
octane_ui_minimaps_portrait_* (64x64, the minimap). Each skin has two pictures: <skin>_select.png (the menus) and
<skin>_icon.png (the HUD and the minimap). Each is fitted into its texture on transparency (kept in proportion,
centred and standing on its bottom edge, in the box the game's own portraits use: BOXES), given the dark outline the game's portraits have, and stored as the
textures are: BC3 in the PS4's 1D-thin tiling, rows from the bottom up (scripts/track_content.py).

    builtin_pack.py --skin-art tools/skin_art ...      (or: skin_portraits.apply(registration, folder, log))
"""
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))

import season_art  # noqa: E402
import track_content as tc  # noqa: E402

# picture -> textures (by their names' ends); a "select" picture stands on the bottom edge
SKINS = {
    'coco_titan': {'select': ['racerportrait_coco_titmn'],
                   'icon': ['racerportrait_coco_titan', 'portrait_coco_titan', 'portrait_coco_titmn']},
    'cortex_angel': {'select': ['racerportrait_cortex_angm'],
                     'icon': ['racerportrait_cortex_angl', 'portrait_cortex_angl', 'portrait_cortex_angm']},
    'papu_sumo': {'select': ['racerportrait_papu_sumn'],
                  'icon': ['racerportrait_papu_sumo', 'portrait_papu_sumo', 'portrait_papu_sumn']},
}
OUTLINE = (0, 0, 0)


# Where the game's own pictures stand in their textures (measured on 1.21's: the menus' skin icons end at row ~128
# of 148, the bottom edge of the menu's card, the race HUD's at ~106 of 128, the minimap's at ~58 of 64; below, only
# transparency): (left, top, right, bottom) as fractions of the size. A picture is fitted into its box, centred
# across and standing on the box's bottom edge (10/12: the first ones filled the whole texture and stuck out of the
# menu's cards).
BOXES = {148: (0.05, 0.0, 0.95, 0.865), 128: (0.04, 0.02, 0.96, 0.83), 64: (0.03, 0.06, 0.97, 0.91)}


def fitted(png, width, height):
    """RGBA bytes (top row first) of the picture fitted into its box of a width x height texture, outlined."""
    from PIL import Image, ImageFilter
    src = Image.open(png).convert('RGBA')
    src = src.crop(src.getbbox() or (0, 0, src.width, src.height))
    ring = max(1, round(width / 50))                        # 3 px at 148, 1 px at 64
    left, top, right, bottom = (round(f * s) for f, s in zip(BOXES.get(width, (0.04, 0.02, 0.96, 0.85)),
                                                             (width, height, width, height)))
    room_w, room_h = right - left - 2 * ring, bottom - top - 2 * ring
    scale = min(room_w / src.width, room_h / src.height)
    size = (max(1, round(src.width * scale)), max(1, round(src.height * scale)))
    pic = src.resize(size, Image.LANCZOS)
    canvas = Image.new('RGBA', (width, height), (0, 0, 0, 0))
    x = left + ring + (room_w - size[0]) // 2
    y = bottom - ring - size[1]
    canvas.paste(pic, (x, y), pic)
    alpha = canvas.getchannel('A').point(lambda a: 255 if a >= 96 else 0)
    ring_alpha = alpha.filter(ImageFilter.MaxFilter(2 * ring + 1))
    out = Image.new('RGBA', (width, height), OUTLINE + (0,))
    out.putalpha(ring_alpha)
    out.alpha_composite(canvas)
    return out.tobytes()


def bc3(width, height, rgba):
    """BC3 blocks (colour and alpha) in the PS4's 1D-thin tiling, rows from the bottom up."""
    across, down = season_art.block_grid(width, height)
    out = bytearray(across * down * 16)
    for by in range((height + 3) // 4):
        for bx in range((width + 3) // 4):
            px = []
            for i in range(16):
                x, y = min(bx * 4 + i % 4, width - 1), min(by * 4 + i // 4, height - 1)
                at = ((height - 1 - y) * width + x) * 4
                px.append(rgba[at:at + 4])
            alphas = [p[3] for p in px]
            hi, lo = max(alphas), min(alphas)
            table = [hi, lo] + [((7 - i) * hi + i * lo) // 7 for i in range(1, 7)] if hi != lo else [hi] * 8
            bits = 0
            for i, a in enumerate(alphas):
                bits |= min(range(8), key=lambda k: abs(table[k] - a)) << (3 * i)
            seen = [p[:3] for p in px if p[3] >= 8] or [p[:3] for p in px]
            fill = bytes(sum(c[k] for c in seen) // len(seen) for k in range(3))
            colour = tc.bc1_block([p[:3] if p[3] >= 8 else fill for p in px])
            c0, c1, _ = struct.unpack('<HHI', colour)
            if c0 == c1:       # one colour: index 0 everywhere is fine in the 4-colour mode too
                colour = struct.pack('<HHI', c0, c1, 0)
            at = season_art.tiled_index(bx, by, across) * 16
            out[at:at + 16] = bytes([hi, lo]) + bits.to_bytes(6, 'little') + colour
    return bytes(out)


def apply(reg, folder, log=print):
    """The registration (path -> bytes) with the skins' portrait textures made from folder's pictures."""
    folder = Path(folder)
    done = 0
    for skin, kinds in SKINS.items():
        for kind, ends in kinds.items():
            png = folder / f'{skin}_{kind}.png'
            for end in ends:
                hits = [p for p in reg if p.lower().startswith('textures/') and f'!octane_ui_{"hud_" if end.startswith("racer") else "minimaps_"}{end}`' in p.lower()]
                if len(hits) != 1:
                    raise ValueError(f'{skin}: texture ...{end} found {len(hits)} times in the registration')
                data = reg[hits[0]]
                w, h, at, size, levels = season_art.image(data)
                pixels = bc3(w, h, fitted(png, w, h))
                if levels != 1 or len(pixels) != size:
                    raise ValueError(f'{hits[0]}: unexpected texture ({w}x{h}, {levels} levels, {size} bytes)')
                reg[hits[0]] = data[:at] + pixels + data[at + size:]
                done += 1
    log(f'skin portraits: {done} textures from {folder.name}')
    return reg
