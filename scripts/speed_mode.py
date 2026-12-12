"""Build Itemless HUD views; native Time Trial rules select unmodified track assets."""
import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

from archive_reader import Archive
from archive_patch import MAX_ARCHIVE_OVERLAYS, read, write_entries_patch
from mod_file_paths import resolve
from widescreen_startup import IGZ
import nsane_mode
import nsane_crates

TRACK_LAYER = re.compile(r'^maps/Octane/(T\d{3}_[^/]+)/[^/]+_(?:Power_Up|Design)\.igz$', re.I)
WUMPA_HUD = 'ui/GuiSharedAssets/Octane_RacerHud_WumpaCount.igz'
ITEM_HUD = 'ui/GuiSharedAssets/Octane_PowerUp.igz'
HUD_ARCHIVES = {
    'update2.pak',
    'juicedomain_race.pak',
    'juicedomain_race_flareday.pak',
    'juicedomain_race_flarenight.pak',
}
NESTED_RACE = re.compile(r'^archives/T5\d{2}_[^/]+\.pak$', re.I)


def hide_hud(blob, root_name):
    igz = IGZ(blob)
    roots = [obj for obj in igz.objects if obj['type'] == 'igGuiPlaceable' and
             obj.get('name') == root_name]
    if len(roots) != 1:
        raise ValueError(f'HUD root was not found: {root_name}')
    result = bytearray(blob)
    struct.pack_into('<f', result, roots[0]['offset'] + 0x60, -10_000.0)
    return bytes(result)


def hide_wumpa_hud(blob):
    return hide_hud(blob, 'Octane_RacerHud_WumpaCount_asset_root')


def race_tracks(archive):
    """Count the shipped race tracks without changing or decompressing their map assets."""
    tracks = {match.group(1).lower() for item in archive.files
              if (match := TRACK_LAYER.fullmatch(item['path']))}
    for entry in archive.files:
        if NESTED_RACE.fullmatch(entry['path']) and 'flyby' not in entry['path'].lower():
            with archive.nested(entry) as nested:
                tracks.update(race_tracks(nested))
    return tracks


# The scripts whose code shapes the overlays: a change to any of them builds them again.
SOURCES = ('speed_mode.py', 'archive_patch.py', 'archive_reader.py',
           'widescreen_startup.py', 'mod_file_paths.py', 'nsane_mode.py', 'nsane_crates.py', 'igz_file.py')


def stamp_of(game, base_patches):
    """What the overlays are made from: these scripts, the game's archives (name, size, time) and
    the overlays they build on (their bytes: the earlier steps write them again each launch)."""
    h = hashlib.sha256()
    game = Path(game).resolve()   # not in the key: a mod launch's view has a new folder each time
    here = Path(__file__).resolve().parent
    for name in SOURCES:
        h.update(name.encode() + b'\0' + (here / name).read_bytes())
    for pak in sorted((game / 'archives').glob('*.pak')):
        source = resolve(pak)
        st = source.stat()
        h.update(f'{pak.name.lower()}:{source.name}:{st.st_size}:{st.st_mtime_ns}\n'.encode())   # as file_stamp
    for path in base_patches:
        h.update(str(Path(path).resolve()).encode() + b'\0' + Path(path).read_bytes())
    return h.hexdigest()


def prepare(game, output, base_patches):
    """Return matching normal/Itemless HUD views and the race track count.

    Their directories and appended asset offsets match, so the runtime can serve
    normal HUD bytes in Arcade/Adventure and Itemless HUD bytes in eligible rooms.
    The views are kept (speed-mode/cache.json) and used again
    while nothing they are made from changed.
    """
    game, output = Path(game), Path(output)
    output.mkdir(parents=True, exist_ok=True)
    cache = output / 'cache.json'
    kept = {}
    stamp = stamp_of(game, base_patches)
    try:
        kept = json.loads(cache.read_text(encoding='utf-8'))
        if kept.get('stamp') == stamp and all(Path(p).is_file() for p in kept['normal'] + kept['speed'] + kept['nsane']):
            return [Path(p) for p in kept['normal']], [Path(p) for p in kept['speed']], kept['tracks']
    except (OSError, ValueError, KeyError, TypeError):
        pass
    from cache_cleanup import discard_files
    if isinstance(kept, dict):
        protected = {Path(path).resolve() for path in base_patches}
        discard_files(output, [path for path in kept.get('normal', []) + kept.get('speed', [])
                               if Path(path).resolve() not in protected])
    cache.unlink(missing_ok=True)  # a build stopped halfway must not be trusted next time
    normal, speed, tracks, nsane = build(game, output, base_patches)
    cache.write_text(json.dumps({'stamp': stamp, 'normal': [str(p) for p in normal],
                                 'speed': [str(p) for p in speed], 'nsane': [str(p) for p in nsane],
                                 'tracks': tracks}), encoding='utf-8')
    return normal, speed, tracks


def nsane_view(output):
    """The archive views of private N.Sane races that prepare() made (the extra crates), or []."""
    try:
        return [Path(p) for p in json.loads((Path(output) / 'cache.json').read_text(encoding='utf-8'))['nsane']]
    except (OSError, ValueError, KeyError, TypeError):
        return []


def build(game, output, base_patches):
    """The views prepare() returns, made from the game's archives."""
    current = {read(path)[1]: Path(path) for path in base_patches}
    entries = {}
    tracks = set()
    crate_views = {}
    # N.Sane's extra crates: a view of their own. Views must keep the same layout, so the other views
    # hold the original file padded to the same length (an igz's sections say where its data ends).
    try:
        crates = nsane_crates.update2_entries(game)
    except (ValueError, OSError, KeyError, IndexError, AssertionError, struct.error) as error:
        print(f'N.SANE crates not added: {error}', file=sys.stderr)
        crates = {}
    for pak in sorted((game / 'archives').glob('*.pak')):
        if pak.name not in ('update.pak', *HUD_ARCHIVES) \
                and not re.match(r'^t\d{3}_.+\.pak$', pak.name, re.I):
            continue
        archive = Archive(pak)
        try:
            tracks.update(race_tracks(archive))
            selected, normal = {}, {}
            for item in archive.files:
                path = item['path']
                if path == WUMPA_HUD and pak.name in HUD_ARCHIVES:
                    original = archive.extract(item)
                    selected[item['index']] = hide_wumpa_hud(original)
                    normal[item['index']] = original
                elif path == ITEM_HUD and pak.name in HUD_ARCHIVES:
                    original = archive.extract(item)
                    # N.Sane Mode's hidden second slot is in both views (src/runtime_nsane.c shows it
                    # only in N.Sane races); without it N.Sane still stores the item, unseen.
                    try:
                        original = nsane_mode.add_second_slot(original)
                    except (ValueError, KeyError, IndexError, StopIteration, struct.error) as error:
                        print(f'N.SANE HUD slot not added to {pak.name}: {error}', file=sys.stderr)
                    selected[item['index']] = hide_hud(original, 'Octane_PowerUp_asset_root')
                    normal[item['index']] = original
            if pak.name == 'update2.pak' and crates:
                base = current.get('/app0/archives/' + pak.name)
                records = {o for o, d in read(base)[2] if len(d) == 16} if base is not None else set()
                table = 0x38 + 4 * len(archive.files)
                free = {i: c for i, c in crates.items() if table + 16 * i not in records}   # a mod's file stays
                for index, (original, changed) in free.items():
                    padded = original + bytes(len(changed) - len(original))
                    selected[index] = normal[index] = padded
                if free:
                    crate_views[pak.name] = {**normal, **{i: c[1] for i, c in free.items()}}
            if selected:
                if selected.keys() != normal.keys() or any(len(selected[i]) != len(normal[i]) for i in selected):
                    raise ValueError(f'Speed and normal asset layouts differ: {pak.name}')
                entries[pak.name] = (normal, selected)
        finally:
            archive.data.close()
            archive._file.close()
    # The game's 40 race tracks; the port's new tracks (scripts/track_content.py) come on top of them.
    try:
        import track_content
        added = {track_content.zone(m) for _folder, m in track_content.packages()}
    except (ImportError, OSError, ValueError):
        added = set()
    if len(tracks - added) != 40:
        raise ValueError(f'Speed test resources incomplete: {len(tracks - added)}/40 tracks, '
                         f'{sorted(entries)}')
    normal_view, speed_view = current.copy(), current.copy()
    nsane_view_files = []
    for name, (normal_entries, speed_entries) in entries.items():
        guest = '/app0/archives/' + name
        normal_target = output / (name + '.normal.bbpatch')
        speed_target = output / (name + '.speed.bbpatch')
        write_entries_patch(normal_target, game / 'archives' / name, guest,
                            normal_entries, current.get(guest))
        write_entries_patch(speed_target, game / 'archives' / name, guest,
                            speed_entries, current.get(guest))
        normal_view[guest], speed_view[guest] = normal_target, speed_target
        if name in crate_views:
            nsane_target = output / (name + '.nsane.bbpatch')
            write_entries_patch(nsane_target, game / 'archives' / name, guest, crate_views[name], current.get(guest))
            nsane_view_files.append(nsane_target)
    if len(normal_view) > MAX_ARCHIVE_OVERLAYS or len(speed_view) > MAX_ARCHIVE_OVERLAYS:
        raise ValueError(f'Speed test exceeds the engine limit of {MAX_ARCHIVE_OVERLAYS} archive overlays: '
                         f'{len(normal_view)}/{len(speed_view)}')
    for guest in normal_view:
        normal_size, _, normal_ranges = read(normal_view[guest])
        speed_size, _, speed_ranges = read(speed_view[guest])
        normal_end = max([normal_size] + [o + len(d) for o, d in normal_ranges])
        speed_end = max([speed_size] + [o + len(d) for o, d in speed_ranges])
        if normal_size != speed_size or normal_end != speed_end:
            raise ValueError(f'Speed and normal archive sizes differ: {guest}')
    return list(normal_view.values()), list(speed_view.values()), len(tracks), nsane_view_files


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('game', type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--base', action='append', default=[], type=Path)
    args = parser.parse_args()
    try:
        normal, speed, count = prepare(args.game, args.out, args.base)
    except (ValueError, OSError, KeyError, IndexError) as error:
        # run.sh then starts without Speed Mode (a damaged game file must not stop the game)
        print(f'ITEMLESS not available: {error}', file=sys.stderr)
        sys.exit(2)
    print('ITEMLESS: HUD overlays prepared; native Time Trial track rules cover', count, 'tracks')
    print('archive_patches=' + '|'.join(map(str, normal)))
    print('private_archive_patches=' + '|'.join(map(str, speed)))
    # private N.Sane races' archive views (the extra crates), as run.py's BB_NSANE_ARCHIVE_PATCHES
    print('nsane_archive_patches=' + '|'.join(map(str, nsane_view(args.out))))


if __name__ == '__main__':
    main()
