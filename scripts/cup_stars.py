"""Cup stars for the port's extra AI difficulties: three hidden stars per cup in ui/octane_cupselect.igz.

The Arcade cup list shows a star per difficulty a cup was won on (Easy, Medium, Hard: the game's own
three bits per cup, 0x119dab0 in eboot.elf). Very Hard, Extreme and Nightmare (src/runtime_race_options.c)
race as the game's Hard, so it records them as Hard. src/runtime_cup_stars.c keeps their wins in the
port's own file and shows these stars for the ones won; the others stay hidden (no empty placeholder).

    the stars: copies of the silver star (the plainest texture), tinted, in a second slanted column
    beside the game's three (Very Hard top, Nightmare bottom, as Easy .. Hard), in the stars group
    (Cup_Stars, the item's composition) so they follow its animations
    hidden (flag 0x400); marker: pivot z (+0x74) = 2000 + difficulty (1 Very Hard .. 3 Nightmare)

The file is patched in every archive whose copy has the stars (update2.pak's, the one the game reads), over
the patch the launch already has for that archive (a 21:9/32:9 layout's own copy of the file).
SPDX-License-Identifier: GPL-2.0-or-later
"""
import hashlib
import json
import struct
import sys
from pathlib import Path

import archive_patch
from archive_reader import Archive
from igz_file import Igz, unpack_offsets
from mod_file_paths import resolve

ENTRY = 'ui/octane_cupselect.igz'
ARCHIVES = ('update2.pak', 'update.pak', 'juicedomain_startscreen.pak')
SOURCE_STAR = 'octane_ui_timetrial_ico_star_silver_tga'
GAME_STARS = ('octane_ui_timetrial_ico_star_gold_tga', 'octane_ui_timetrial_ico_star_silver_tga',
              'octane_ui_timetrial_ico_star_velo_tga')     # Easy, Medium, Hard
MARK = 2000.0
COLUMN = 42.0       # the new column's distance to the right of the game's stars
# RGBA multiplied with the silver star, going on from the game's bronze, silver and gold:
# orange (Very Hard), deep red (Extreme), dark violet (Nightmare)
TINTS = ((1.0, 0.55, 0.12, 1.0), (1.0, 0.12, 0.08, 1.0), (0.55, 0.12, 0.85, 1.0))
FORMAT = 1


def _handle_names(g):
    f = g.fixup('EXNM')
    names, k = {}, 0
    for i in range(f[1]):
        name, space = struct.unpack_from('<2I', f[3], 8 * i)
        if space & 0x80000000:
            names[0x80000000 | k] = g.strings[name]
            k += 1
    return names


class NoStars(ValueError):
    """A copy of the file without the game's cup stars (update.pak's, the start screen's, a mod's)."""


def add_stars(blob):
    """The file with the three hidden stars added to the cup item's stars group."""
    g = Igz(blob)
    present = {f[0] for f in g.fixups}
    if not {'EXNM', 'RHND'} <= present:   # no named assets: no stars to copy
        raise NoStars('no asset handles in this copy')
    for tag in ('RHND', 'RNEX'):
        if tag not in g.sites and tag in present:
            g.sites[tag] = g.read_list(tag, unpack_offsets)
    names = _handle_names(g)
    if SOURCE_STAR not in names.values():
        raise NoStars('no cup stars in this copy')
    placeables = [(off, g.sizes[g.u64(off)]) for off, kind in g.objects() if kind == 'igGuiPlaceable']
    if any(MARK < struct.unpack_from('<f', g.data, off + 0x74)[0] <= MARK + 3 for off, _ in placeables):
        raise ValueError('the extra stars are already there')

    def by_asset(asset):
        hits = [(off, size) for off, size in placeables if names.get(g.u32(off + 0x38)) == asset]
        if len(hits) != 1:
            raise ValueError(f'star {asset} not recognized')
        return hits[0]

    stars = [by_asset(asset)[0] for asset in GAME_STARS]
    source, source_size = by_asset(SOURCE_STAR)
    group = g.u64(source + 0x40)
    if not group or any(g.u64(star + 0x40) != group for star in stars):
        raise ValueError('stars group not recognized')

    def drop(site):
        g.set_u64(site, 0)
        if site in g.sites['ROFS']:
            g.sites['ROFS'].remove(site)

    def pointer(site, value):
        g.set_u64(site, value)
        g.add_site('ROFS', site)

    def clone(off, size):
        new = g.append(bytes(g.data[off:off + size]))
        for tag, sites in g.sites.items():
            for site in [s for s in sites if off <= s < off + size]:
                g.add_site(tag, new + site - off)
        g.set_u32(new + 8, 1)       # reference count: the group's table
        return new

    def table(children):
        old = g.u64(group + 0x48)
        new = g.append(bytes(g.data[old:old + 0x28]) + bytes(8 * len(children)))
        if old in g.sites['RVTB']:
            g.add_site('RVTB', new)
        g.set_u32(new + 8, 1)
        n = len(children)
        g.set_u32(new + 0x0c, n)
        g.set_u32(new + 0x10, n)
        g.set_u32(new + 0x18, 8 * n)
        pointer(new + 0x20, new + 0x28)
        for i, child in enumerate(children):
            pointer(new + 0x28 + 8 * i, child)
        return new

    added = []
    for level, (star, tint) in enumerate(zip(stars, TINTS), 1):
        p = clone(source, source_size)
        pointer(p + 0x40, group)
        x, y = struct.unpack_from('<ff', g.data, star + 0x60)
        struct.pack_into('<ff', g.data, p + 0x60, x + COLUMN, y)
        struct.pack_into('<4f', g.data, p + 0xc0, *tint)
        struct.pack_into('<f', g.data, p + 0x74, MARK + level)
        g.set_u32(p + 0x0c, g.u32(p + 0x0c) | 0x400)
        for site in (p + 0x48, p + 0xe8, p + 0xf0):
            drop(site)
        added.append(p)
    old = g.u64(group + 0x48)
    kids = [g.u64(g.u64(old + 0x20) + 8 * i) for i in range(g.u32(old + 0x0c))]
    pointer(group + 0x48, table(kids + added))
    # draw order (+0x50 next, +0x58 previous): the group's children come before the group;
    # the new stars go after the last of them, over everything else in the group
    last = next((k for k in kids if g.u64(k + 0x50) == group), None)
    if last is None:
        raise ValueError('stars draw order not recognized')
    chain = [last] + added + [group]
    for a, b in zip(chain, chain[1:]):
        pointer(a + 0x50, b)
        pointer(b + 0x58, a)
    return g.build()


def copies(game):
    """{archive name: path} of the archives that may hold the file."""
    found = {}
    for name in ARCHIVES:
        path = resolve(Path(game) / 'archives' / name)
        if path.is_file():
            found[name] = path
    return found


def current(archive, path, entry, base_patch):
    """The entry as the game reads it now: base_patch's replacement for it, else the archive's."""
    replaced = archive_patch.replaced_entry(path, len(archive.files), entry['index'], base_patch)
    return replaced if replaced is not None else bytes(archive.extract(entry))


def prepare(game, out, base, log=print):
    """{guest archive: patch file} with the stars in every copy of the file, each over the patch base
    ({guest: patch file}) has for its archive. Kept between launches while the archives and the base
    patches are the same."""
    folder = Path(out) / 'cup_stars'
    made = {}
    code = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
    for name, path in copies(game).items():
        guest = f'/app0/archives/{name}'
        target = folder / (Path(name).stem.lower() + '.bbpatch')
        base_patch = base.get(guest)
        stat = path.stat()
        stamp = {'format': FORMAT, 'code': code, 'archive': [stat.st_size, stat.st_mtime_ns],
                 'base': hashlib.sha256(Path(base_patch).read_bytes()).hexdigest() if base_patch else None}
        stamp_file = folder / (Path(name).stem.lower() + '.stamp.json')
        try:
            if json.loads(stamp_file.read_text(encoding='utf-8')) == stamp and target.is_file():
                made[guest] = target
                continue
        except (OSError, ValueError):
            pass
        archive = Archive(path)
        try:
            entry = next((f for f in archive.files if f['path'].lower() == ENTRY), None)
            if entry is None:
                continue
            new = add_stars(current(archive, path, entry, base_patch))
        except NoStars:
            continue
        finally:
            archive.data.close()
            archive._file.close()
        Igz(new)  # it must read back
        folder.mkdir(parents=True, exist_ok=True)
        stamp_file.unlink(missing_ok=True)   # a patch written without its stamp is made again next time
        # override: base may replace this entry (a widescreen layout's copy): the stars go over it
        archive_patch.write_entries_patch(target, path, guest, {entry['index']: new}, base_patch,
                                          override={entry['index']})
        stamp_file.write_text(json.dumps(stamp), encoding='utf-8')
        made[guest] = target
    if folder.is_dir():
        from cache_cleanup import discard_files
        active = set(made.values())
        stale = [p for p in folder.glob('*.bbpatch') if p not in active]
        discard_files(folder, [*stale, *(p.with_suffix('.stamp.json') for p in stale)], log)
    return made


def with_stars(game, out, archives, log=print):
    """BB_ARCHIVE_PATCHES ('|'-separated patch files) with the stars added over it (prepare)."""
    base = {archive_patch.read(p)[1]: Path(p) for p in archives.split('|') if p}
    base.update(prepare(game, out, base, log=log))
    return '|'.join(str(Path(p).resolve()) for p in base.values())


if __name__ == '__main__':
    import argparse
    parser = argparse.ArgumentParser(description='Add the extra difficulties\' cup stars (prints BB_ARCHIVE_PATCHES).')
    parser.add_argument('game')
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--archive-patches', default='')
    args = parser.parse_args()
    print(with_stars(args.game, args.out, args.archive_patches, log=lambda m: print(m, file=sys.stderr)))
