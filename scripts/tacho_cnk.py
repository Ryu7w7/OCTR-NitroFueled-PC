"""Tacho: the packages that are part of the port (scripts/tacho_cnk/*.zip), by calum with his permission:
- cnk-restored-tacho.zip: Crash Nitro Kart Restored, its three parts switched in Options > Crash Nitro Kart, and the
  Sound page's menu music streams.
- loadouts-tacho.zip: Customisation Loadouts, switched in Options > Game.
They are made for the USA game (CUSA13795 1.21); the European one (CUSA14876 1.21) gets their copies: <name>-eu.zip
holds each copy's mod.json and the files that differ (tools/tacho_cnk_eu.py), put together with the USA package's
others in mod-state/tacho-eu (eu_package).
They are not in the mods folder nor in the launcher's Mods tab. The options are in tacho_options.txt, beside the saves
(src/runtime_tacho_options.c), the mods on until the player turns one off; a change applies at the next start.
mod_packages.py adds the packages active() names: with none on, a launch is the same as without this file.
online_content.py allows them in public rooms and Ranked, by content (OWN_MANIFESTS, APPROVED_MOD_PATCHES: a package
made again needs its digests there). The menu music is served with the port's own files (online_mode.py; offline_map() without it), so it needs no package.
"""
import hashlib
import json
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent / 'tacho_cnk'
USA, EU = 'CUSA13795', 'CUSA14876'
CNK, CNK_ID = HERE / 'cnk-restored-tacho.zip', 'tacho-cnk-restored'
LOADOUTS, LOADOUTS_ID = HERE / 'loadouts-tacho.zip', 'tacho-loadouts'
OPTIONS = {'cnk_track_order': 'track-order', 'cnk_race_sounds': 'race-music', 'cnk_velo_laugh': 'velo-laugh'}


def read_file(progress_dir):
    path, values = Path(progress_dir) / 'tacho_options.txt', {}
    if path.is_file():
        for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
            name, _, value = line.partition('=')
            values[name.strip()] = value.strip()
    return values


def read_options(progress_dir):
    """CNK's parts: {package option: on}"""
    saved = read_file(progress_dir)
    return {key: saved.get(name, '1') != '0' for name, key in OPTIONS.items()}


def eu_package(path, cache):
    """the European game's copy of the package at path: its -eu.zip's files, the others the USA package's (the same
    bytes), in cache (made again only when the -eu.zip changes)"""
    delta = path.with_name(path.stem + '-eu.zip')
    digest = hashlib.sha256(delta.read_bytes()).hexdigest()
    target = Path(cache) / f'{path.stem}-eu-{digest[:16]}.zip'
    if target.is_file():
        return target
    target.parent.mkdir(parents=True, exist_ok=True)
    partial = target.with_suffix('.part')
    with zipfile.ZipFile(delta) as own, zipfile.ZipFile(path) as usa, zipfile.ZipFile(partial, 'w') as out:
        manifest = own.read('mod.json')
        names = set(own.namelist())

        def put(name, data):
            info = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))   # the same bytes each time: the same package
            info.compress_type = zipfile.ZIP_DEFLATED
            out.writestr(info, data)
        put('mod.json', manifest)
        for record in json.loads(manifest)['files']:
            data = (own if record['file'] in names else usa).read(record['file'])
            if hashlib.sha256(data).hexdigest() != record['sha256']:
                raise ValueError(f'{delta.name}: {record["file"]} is not the file it names')
            put(record['file'], data)
    for old in target.parent.glob(f'{path.stem}-eu-*.zip'):
        old.unlink()
    partial.replace(target)
    return target


def active(env, data, title_id, mods_root, game):
    """{id: package} of this launch (the USA game's, or the European game's copies), CNK's parts saved as its mod
    options"""
    if title_id not in (USA, EU) or not (Path(game) / 'archives/update2.pak').is_file():
        return {}
    cache = Path(mods_root).parent / 'mod-state' / 'tacho-eu'

    def package(path):
        return path if title_id == USA else eu_package(path, cache)
    progress = env.get('BB_PROGRESS_DIR') or env.get('BB_USER_DIR') or Path(data) / 'user'
    parts, found = read_options(progress), {}
    if any(parts.values()):
        import mod_format
        import mod_options
        mod_options.save(Path(mods_root).parent / 'mod-state' / 'options.json', CNK_ID, mod_format.inspect_zip(CNK)[0], parts)
        found[CNK_ID] = package(CNK)
    if read_file(progress).get('loadouts', '1') != '0':
        found[LOADOUTS_ID] = package(LOADOUTS)
    return found


def only_built_in(env):
    """whether the packages in use are all the port's own: they change no menu or HUD shape, so an aspect ratio
    that cannot be used starts the game at 16:9, as without mods, instead of refusing to start it"""
    import builtin_content   # the port's own content too
    used = [n for n in env.get('BB_MOD_PACKAGES_USED', '').split(',') if n]
    return bool(used) and set(used) <= {CNK_ID, LOADOUTS_ID, *builtin_content.ids(env.get('BB_DATA_DIR'))}


def menu_music(out):
    """{path in the game: file}: the Sound page's menu music streams, taken out of the package into out"""
    made = {}
    with zipfile.ZipFile(CNK) as z:
        sums = {f['file']: f['sha256'] for f in json.loads(z.read('mod.json'))['files']}
        for op in json.loads(z.read('mod.json'))['operations']:
            name = op['payload']
            target = Path(out) / 'menu-music' / (sums[name][:16] + '.snd')
            if not target.is_file() or hashlib.sha256(target.read_bytes()).hexdigest() != sums[name]:
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(z.read(name))
            made[op['target'].casefold()] = target
    return made


def offline_map(game, out, env):
    """The same for a game started offline (no online menus): added to the mods' file map"""
    from mod_file_paths import records
    from mod_overlays import file_map
    files = {**menu_music(out), **records()[1]}
    target = Path(out) / 'menu-music' / 'files.map'
    file_map(game, target, Path(out) / 'menu-music' / 'dirs', [(Path(name), source) for name, source in files.items()])
    env['BB_MOD_FILE_MAP'] = str(target.resolve())
    env.setdefault('BB_MOD_SOURCE_GAME', str(game))
