# SPDX-License-Identifier: GPL-2.0-or-later
"""CROSSWORLD in the Local Arcade's list of modes (ui/Octane_MainMenu_LocalArcade.igz), below Crystal Challenge.

The button is a copy of Single Race's, with its picture; its icon and pattern are Hyper Spaceway's, which the track
selection of the same menu has loaded already. Its script gives the game the race mode MODE instead of 1:
src/runtime_crossworld.c takes that number, tells the game it is a single race, and adds the tracks when it loads.
Nine buttons take the place of eight: the list is a little smaller.
"""
import struct
import sys
from collections import Counter
from pathlib import Path

ASSET = 'ui/octane_mainmenu_localarcade.igz'
MODE = 101                          # ARCADE_MODE in src/runtime_crossworld.c
NAME = 'Comp__Menu_ButtonWithIcon'
FIRST, LAST = NAME, NAME + '006'    # Single Race, Crystal Challenge
ROOT, IMAGE = 'Null_Asset_ButtonRoot', 'Comp__SingleRaceImage'
ITEM, BEHAVIORS = NAME + '_GuiBehaviorOctaneNavigationItem', NAME + '_behaviors'
SCRIPT = 'Scripts_Graph_Octane_Button_Select_Mode'
NEW, NEW_IMAGE = NAME + '_Crossworld', 'Comp__CrossworldImage'
LABEL = 'Warped'               # the mode's name on the screen (the user, 2026-12-26); Crossworld everywhere in the code
MATERIALS = 'LevelSelect_materials'
ICON, PATTERN = 'LevelIcon_HyperSpaceway', 'LevelBackground_HyperSpaceway'
# igGuiPlaceable
CHILDREN, PREVIOUS, NEXT, POSITION, SCALE, PLACED_BEHAVIORS = 0x48, 0x50, 0x58, 0x60, 0x84, 0xE8
# CGuiBehaviorOctaneNavigationItem
TEXT, UP, DOWN, ICON_AT, PATTERN_AT, IMAGE_AT = 0xE8, 0x110, 0x118, 0x158, 0x178, 0x198
RACE_MODE = 0x60                    # the script's own fields
SMALLER = 0.9


def button(data):
    tools = str(Path(__file__).resolve().parent)
    if tools not in sys.path:
        sys.path.insert(0, tools)
    from graphics_tab import fnv1a
    from racer_registry import File, MASK, NAMED
    f = File(data)
    at = {n: o for n, o in f.roots()[2]}
    if NEW in at:
        return data
    before = len(f.data), Counter(f.ref(s) for s in f.sites['ROFS'])
    need = (FIRST, LAST, ROOT, IMAGE, ITEM, BEHAVIORS, SCRIPT)
    if any(n not in at for n in need):
        raise ValueError('the arcade menu is not as in 1.21')
    first, last, root, image, item, script = (at[n] for n in (FIRST, LAST, ROOT, IMAGE, ITEM, SCRIPT))
    end = min(s for s in f.starts if s > script)
    rows = f.items(f.ref(root + CHILDREN))
    xy = lambda o: struct.unpack_from('<2f', f.data, o + POSITION)
    rows.sort(key=lambda o: xy(o)[1])
    if (len(rows) != 8 or rows[0] != first or rows[-1] != last or f.ref(first + PLACED_BEHAVIORS) != at[BEHAVIORS]
            or f.items(at[BEHAVIORS]) != [item, script] or f.u32(script + RACE_MODE) != 1
            or f.ref(item + UP) != last or f.ref(item + IMAGE_AT) != image
            or f.ref(image + NEXT) != root or struct.unpack_from('<2f', f.data, root + SCALE) != (1.0, 1.0)):
        raise ValueError('the arcade menu is not as in 1.21')
    last_item = next(o for o in f.items(f.ref(last + PLACED_BEHAVIORS)) if f.typed[o] == f.typed[item])
    if f.ref(last_item + DOWN) != first:
        raise ValueError('the arcade menu\'s last button does not lead to the first')

    # --- the copies
    def outside(name):
        entry, block = struct.pack('<2I', fnv1a(name), fnv1a(MATERIALS)), f.fixup('EXID')
        table = [bytes(block[3][8 * i:8 * i + 8]) for i in range(block[1])]
        if entry not in table:
            table.append(entry)
            raw = b''.join(table)
            raw += bytes(-(block[2] + len(raw)) % 4)
            block[1], block[3], block[4] = len(table), raw, block[2] + len(raw)
        return table.index(entry)

    def block(source, size):
        """the bytes at source, with the same references: those to places inside it, to the copy's"""
        new = f.append(bytes(f.data[source:source + size]))
        for tag, site in list(f.sites_in(source, size)):
            f.add_site(tag, new + site - source)
            if tag == 'ROFS' and source <= f.ref(site) < source + size:
                f.set_u64(new + site - source, (f.u64(site) & ~MASK) | new + f.ref(site) - source)
        f.add_site('RVTB', new)
        return new

    def refer(site, target):
        f.set_u64(site, (f.u64(site) & ~MASK) | target)
        f.add_site('ROFS', site)

    new_item = block(item, f.size(item))
    for site in [s for t, s in f.sites_in(new_item, f.size(item)) if t == 'ROFS']:
        if f.typed[f.ref(site)] in ('CTimer', 'igGuiAnimationCategory'):        # its own, not shared
            refer(site, block(f.ref(site), f.size(f.ref(site))))
    new_script = block(script, end - script)
    behaviors = block(at[BEHAVIORS], f.size(at[BEHAVIORS]))
    places = f.append(bytes(16))
    refer(places, new_item)
    refer(places + 8, new_script)
    refer(behaviors + 0x20, places)
    new, new_image = block(first, f.size(first)), block(image, f.size(image))

    # --- what the button does
    f.set_u32(new_script + RACE_MODE, MODE)
    f.set_u64(new_item + TEXT, f.string_index(LABEL))
    f.add_site('RSTT', new_item + TEXT)
    for place, name in ((ICON_AT, ICON), (PATTERN_AT, PATTERN)):
        if new_item + place not in f.sites['RHND'] or f.u32(new_item + place) & NAMED:
            raise ValueError('the arcade menu\'s button has no icon')
        f.set_u32(new_item + place, outside(name))
    refer(new_item + IMAGE_AT, new_image)
    refer(new + PLACED_BEHAVIORS, behaviors)
    refer(new_item + UP, last)
    refer(new_item + DOWN, first)
    refer(last_item + DOWN, new)
    refer(item + UP, new)

    # --- where it is: the list's way goes on, and all of it keeps its middle and its height
    step = tuple((b - a) / (len(rows) - 1) for a, b in zip(xy(rows[0]), xy(rows[-1])))
    struct.pack_into('<2f', f.data, new + POSITION, *(a + b for a, b in zip(xy(last), step)))
    for row in rows + [new]:
        struct.pack_into('<2f', f.data, row + POSITION, *(a - b / 2 for a, b in zip(xy(row), step)))
    struct.pack_into('<2f', f.data, root + SCALE, SMALLER, SMALLER)

    # --- in the menu: the order everything is drawn in, and each one's parent
    def after(one, other):
        """other is drawn next to one, on its NEXT side"""
        following = f.ref(one + NEXT)
        refer(one + NEXT, other)
        refer(other + PREVIOUS, one)
        refer(other + NEXT, following)
        refer(following + PREVIOUS, other)
    after(image, new_image)
    after(root, new)
    for parent, child in ((root, new), (f.ref(image + 0x40), new_image)):
        table = f.ref(parent + CHILDREN)
        was, length = f.ref(table + 0x20), 8 * f.u32(table + 0xC)
        f.grow(table, [child])
        for tag, site in list(f.sites_in(was, length)):     # its old data refers to nothing: no extra references
            f.sites[tag].remove(site)
    added = {NEW: new, NEW + '_behaviors': behaviors, NEW + '_item': new_item, NEW + '_script': new_script,
             NEW_IMAGE: new_image}
    lists = f.roots()
    for lst, values, size in ((lists[0], list(added.values()), 8), (lists[1], list(added), 16)):
        was, length = f.ref(lst + 0x20), size * f.u32(lst + 0xC)
        f.grow(lst, values, size)
        for tag, site in list(f.sites_in(was, length)):
            f.sites[tag].remove(site)

    # each object's count of references. A placeable's are two, the file's list and its parent's: its children, its
    # neighbours and the buttons that lead to it do not count. With those counted too (v0.9.13) the menu was never
    # destroyed, its scripts' types stayed registered in memory given back, and the next race closed the game (0x14a94d9)
    now = Counter(f.ref(s) for s in f.sites['ROFS'])
    for o, kind in list(f.objects()):
        if kind == 'igGuiPlaceable':
            if o >= before[0]:
                f.set_u32(o + 8, f.u32(o + 8) & ~0x7FFFF | 2)
            continue
        count = now[o] if o >= before[0] else (f.u32(o + 8) & 0x7FFFF) + now[o] - before[1][o]
        f.set_u32(o + 8, f.u32(o + 8) & ~0x7FFFF | count)
    return f.build()
