#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Merge loose-file mods through links, preserving the original game and mod files."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile

# Top-level folders of the game's dvdroot_ps4: a mod made of these is a dvdroot_ps4 itself.
GAME_FOLDERS = {'action', 'chr', 'event', 'facegen', 'font', 'map', 'menu', 'movie', 'msg', 'mtd',
                'obj', 'other', 'param', 'paramdef', 'parts', 'remo', 'script', 'sfx', 'shader',
                'sound'}


def child(folder, name):
    """`name` inside `folder`, matching an existing entry case-insensitively (mods made on
    Windows often differ from the game's lower-case names)."""
    folder = Path(folder)
    for entry in (folder.iterdir() if folder.is_dir() else ()):
        if entry.name.casefold() == name.casefold():
            return entry
    return folder / name


def content_root(folder):
    """(root, prefix): where a mod's files are and the game path they go to, or None.

    Accepted layouts: <mod>/dvdroot_ps4, <mod>/app0/dvdroot_ps4, <mod>/CUSA03173/dvdroot_ps4,
    one wrapper folder around any of these (an archive extracted into a folder of its name), and
    the game's folders without dvdroot_ps4 (<mod>/chr, <mod>/parts, ...)."""
    folder = Path(folder)
    if not folder.is_dir():
        return None
    for wrapper in ('', 'app0', 'CUSA13795', 'CUSA14876', 'CUSA03173'):
        base = child(folder, wrapper) if wrapper else folder
        dvdroot = child(base, 'dvdroot_ps4')
        if dvdroot.is_dir() or child(base, 'archives').is_dir():
            return base, ''
    entries = [e for e in folder.iterdir() if not e.name.startswith('.')]
    folders = [e for e in entries if e.is_dir()]
    if folders and all(e.name.casefold() in GAME_FOLDERS for e in folders):
        return folder, 'dvdroot_ps4'
    if len(folders) == 1 and not [e for e in entries if e.is_file() and
                                  e.suffix.casefold() not in ('.txt', '.md', '.jpg', '.png', '.ini')]:
        return content_root(folders[0])
    return None


def discover(root):
    """Named mods: folders of `root` with an accepted layout (content_root)."""
    root = Path(root)
    if not root.is_dir():
        return []
    return sorted((p.name for p in root.iterdir() if p.is_dir() and content_root(p)),
                  key=lambda name: (name.casefold(), name))


def selected(root, config):
    available = discover(root)
    if not config or not Path(config).is_file():
        return available
    settings = json.loads(Path(config).read_text())
    disabled_names = settings.get('disabled', [])
    if not isinstance(disabled_names, list) or not all(isinstance(n, str) for n in disabled_names):
        raise ValueError('Disabled mods must be a list of folder names')
    disabled = set(disabled_names)
    order = settings.get('order', [])
    if not isinstance(order, list) or not all(isinstance(n, str) for n in order):
        raise ValueError('Mod order must be a list of folder names')
    # New folders are enabled automatically and appended in alphabetical order.
    return list(dict.fromkeys(n for n in [*order, *available]
                             if n in available and n not in disabled))


def mod_files(folder):
    """(game path, source) of every file a mod replaces or adds under dvdroot_ps4."""
    layout = content_root(folder)
    if not layout:
        raise ValueError(f'{folder}: expected dvdroot_ps4 (or chr/, parts/, ...) inside the mod folder')
    root, prefix = layout
    root = root.resolve()
    for directory, folders, files in os.walk(root, followlinks=False):
        directory = Path(directory)
        for name in [*folders, *files]:
            if (directory / name).is_symlink():
                raise ValueError(f'Mod symlinks are unsupported: {directory / name}')
        for name in sorted(files):
            source = directory / name
            relative = Path(prefix) / source.relative_to(root) if prefix else source.relative_to(root)
            # Readme/metadata stay outside the mounted game. This loader handles assets;
            # executable patches use the existing patch compiler, with address validation.
            if relative.parts[0].casefold() not in ('dvdroot_ps4', 'archives'):
                if relative.parts[0].casefold() in ('eboot.bin', 'sce_module', 'sce_sys'):
                    raise ValueError(f'Executable/system replacement is unsupported: {source}')
                continue
            if not source.is_file():
                raise ValueError(f'Not a regular mod file: {source}')
            yield relative, source


# Windows without the symlink privilege (Developer Mode off): directories become junctions,
# files hard links. Those are not symlinks, so the overlay remembers what it linked and where to.
# A game file is never copied; a mod's file (copy=True) is when it cannot be linked: hard links
# only reach the same volume, and the overlay sits beside a game on another drive than the mods.
LINKED = {}


def make_link(link, target, copy=False):
    from mod_components import plain_path
    folder = target.is_dir()
    # Windows makes no working link to a folder from its extended-length form (a deep game folder).
    place = plain_path(target) if folder else target
    try:
        link.symlink_to(place, target_is_directory=folder)
        return
    except OSError:
        if os.name != 'nt':
            raise
    if folder:
        import _winapi
        _winapi.CreateJunction(str(place), str(link))
    else:
        try:
            os.link(target, link)
        except OSError as error:
            if copy:
                shutil.copy2(target, link)
                return
            raise OSError('Mod overlays require filesystem links; no game files will be copied. '
                          'Enable Windows Developer Mode or keep mods and game on the same volume: '
                          + str(target)) from error
    LINKED[str(link)] = target


def symlinks_work(directory):
    probe = Path(tempfile.mkdtemp(prefix='link-test-', dir=directory))
    try:
        (probe / 'link').symlink_to(probe, target_is_directory=True)
        return True
    except OSError:
        return False
    finally:
        shutil.rmtree(probe, ignore_errors=True)


def links_available(out, game):
    """Whether build_overlay can make its view: FAT32/exFAT drives (and others without links) cannot hold
    symbolic links, junctions or hard links (12/12: players' external drives no longer started since the
    new tracks made the view on every launch, v0.9.5)."""
    out = Path(out).resolve(); game = Path(game).resolve(strict=True)
    out.mkdir(parents=True, exist_ok=True)
    if symlinks_work(out):
        return True
    if os.name != 'nt':
        return False
    place = out if same_drive(out, game) else game.parent
    try:
        probe = Path(tempfile.mkdtemp(prefix='link-test-', dir=place))
    except OSError:
        return False
    try:
        import _winapi
        (probe / 'file').write_bytes(b'')
        _winapi.CreateJunction(str(probe), str(probe / 'junction'))
        os.rmdir(probe / 'junction')
        os.link(probe / 'file', probe / 'hard')
        return True
    except OSError:
        return False
    finally:
        shutil.rmtree(probe, ignore_errors=True)


def same_drive(a, b):
    from mod_components import plain_path   # a deep game folder comes in extended-length form
    return plain_path(a).drive.casefold() == plain_path(b).drive.casefold()


VIEW_NAME = re.compile(r'mod-game-[A-Za-z0-9_]{8}')


def remove_view(view):
    """A view (build_overlay) taken away: its links and junctions removed, never what they point to (the game's
    files), its own folders and the mods' copied files deleted. Errors are left: the next start tries again."""
    view = Path(view)
    def clear(folder):
        with os.scandir(folder) as entries:
            for entry in entries:
                path = Path(entry.path)
                try:
                    if entry.is_symlink() or (hasattr(path, 'is_junction') and path.is_junction()):
                        if entry.is_dir(follow_symlinks=False) or (hasattr(path, 'is_junction') and path.is_junction()):
                            os.rmdir(path)
                        else:
                            path.unlink()
                    elif entry.is_dir(follow_symlinks=False):
                        clear(path)
                        os.rmdir(path)
                    else:
                        path.unlink()   # a hard link or a mod's copy: the game's own file keeps its other name
                except OSError:
                    pass
    if view.is_symlink() or (hasattr(view, 'is_junction') and view.is_junction()) or not view.is_dir():
        return
    clear(view)
    try:
        os.rmdir(view)
    except OSError:
        pass


def remove_stale_views(out, game, log=print, now=None):
    """The views earlier launches left (12/12: a game closed abruptly left out/mod-game-*, ~22 GB each in the
    Explorer though only links): those in out (this launch holds its lock: none is in use) and, a day old, those
    beside the game (made there when hard links had to stay on the game's drive; another installation's game could
    still be using a newer one)."""
    import time
    now = now or time.time()
    found = 0
    places = [(Path(out), 0)]
    try:
        places.append((Path(game).resolve().parent, 24 * 3600))
    except OSError:
        pass
    for place, age in places:
        try:
            folders = [p for p in place.iterdir() if VIEW_NAME.fullmatch(p.name) and p.is_dir()]
        except OSError:
            continue
        for folder in folders:
            try:
                if age and now - folder.stat().st_mtime < age:
                    continue
            except OSError:
                continue
            remove_view(folder)
            found += not folder.exists()
    if found:
        log(f'Mods: {found} game view(s) left by earlier launches removed')
    return found


def file_map_view(game, out, content, env):
    """The game as it is, with the port's new tracks (content: [(relative path, file)]) served by the
    runtime's file map (BB_MOD_FILE_MAP, scripts/mod_overlays.py) beside the packages' files: no view and
    no links, for drives without them. The tracks come first, as in the view."""
    from mod_file_paths import records
    from mod_overlays import file_map
    game = Path(game).resolve(strict=True)
    files = dict(records()[1])
    for relative, source in content:
        files[relative.as_posix().casefold()] = Path(source)
    target = Path(out) / 'track-files' / 'files.map'
    target.parent.mkdir(parents=True, exist_ok=True)
    dirs = target.parent / 'dirs'
    shutil.rmtree(dirs, ignore_errors=True)
    file_map(game, target, dirs, [(Path(name), source) for name, source in files.items()])
    env['BB_MOD_FILE_MAP'] = str(target.resolve())
    from mod_components import plain_path
    env['BB_MOD_FILE_DIRS'] = str(plain_path(dirs.resolve()))   # the engine adds the rest with its own slashes
    env.setdefault('BB_MOD_SOURCE_GAME', str(game))
    return game


def is_link(path):
    return path.is_symlink() or str(path) in LINKED or (hasattr(path, 'is_junction') and path.is_junction())


def link_target(path):
    return LINKED.get(str(path)) or path.resolve(strict=True)


def remove_link(path):
    if hasattr(path, 'is_junction') and path.is_junction():
        os.rmdir(path)
    else:
        path.unlink()
    LINKED.pop(str(path), None)


def expand(directory):
    """Materialize one directory level; never write through a directory link."""
    if is_link(directory):
        target = link_target(directory)
        if not target.is_dir():
            raise ValueError(f'File/directory conflict at {directory.name}')
        remove_link(directory)
        directory.mkdir()
        for entry in target.iterdir():
            make_link(directory / entry.name, entry)
    elif directory.exists() and not directory.is_dir():
        raise ValueError(f'File/directory conflict at {directory.name}')
    else:
        directory.mkdir(exist_ok=True)


def build_overlay(game, out, mods, replacements=None):
    game = Path(game).resolve(strict=True)
    replacements = list(replacements or [])
    owners = {}
    for name, root in mods:
        count = 0
        for relative, source in mod_files(root):
            key = relative.as_posix().casefold()
            if key in owners:
                print(f'Mods: {relative}: {owners[key]} -> {name}', file=sys.stderr)
            owners[key] = name
            replacements.append((relative, source))
            count += 1
        print(f'Mods: {name}: {count} files', file=sys.stderr)
    if not replacements:
        return game
    out = Path(out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    if os.name == 'nt' and not symlinks_work(out) and not same_drive(out, game):
        # Hard links only reach files on the same volume: the overlay goes beside the game.
        out = game.parent
    overlay = Path(tempfile.mkdtemp(prefix='mod-game-', dir=out))
    try:
        for entry in game.iterdir():
            make_link(overlay / entry.name, entry)
        replaced = added = 0
        for relative, source in replacements:
            # Each component takes the game's spelling when it exists in another case.
            parent = overlay
            for part in relative.parts[:-1]:
                parent = child(parent, part)
                expand(parent)
            destination = child(parent, relative.parts[-1])
            if is_link(destination):
                replaced += link_target(destination).is_relative_to(game)
                remove_link(destination)
            elif destination.exists():
                raise ValueError(f'File/directory conflict: {relative}')
            else:
                added += 1
            make_link(destination, source, copy=True)
        print(f'Mods: {replaced} game files replaced, {added} added', file=sys.stderr)
        return overlay
    except BaseException:
        shutil.rmtree(overlay)
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('game', type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--mods-dir', required=True, type=Path)
    parser.add_argument('--config', type=Path)
    parser.add_argument('--enabled', choices=('0', '1'), default='1')
    parser.add_argument('--env-out', type=Path, help='run.sh: where a drive without links writes the file map\'s '
                        'settings (KEY=value lines) instead of a view')
    args = parser.parse_args()
    remove_stale_views(args.out, args.game, log=lambda line: print(line, file=sys.stderr))
    layers = []
    # The port's new tracks (scripts/track_content.py): each package's level archive, always (their
    # registration is in the port's update3.pak, scripts/graphics_tab.py).
    content = []
    try:
        import track_content
        content = track_content.level_archives()
        for relative, _source in content:
            print(f'Tracks: {relative.name}', file=sys.stderr)
    except (ImportError, OSError, ValueError) as error:
        print(f'Tracks: none ({error})', file=sys.stderr)
    if args.enabled == '1':
        # shadPS4's loose overlay convention, beside the original game.
        legacy = Path(str(args.game.resolve()) + '-mods')
        if legacy.is_dir():
            layers.append((legacy.name, legacy))
        # A directly selected loose overlay is also accepted.
        if child(args.mods_dir, 'dvdroot_ps4').is_dir():
            layers.append((args.mods_dir.name, args.mods_dir))
        else:
            for name in selected(args.mods_dir, args.config):
                layers.append((name, args.mods_dir / name))
    if args.env_out and not layers and content and (os.environ.get('BB_NO_FILE_LINKS') == '1'
                                                    or not links_available(args.out, args.game)):
        # A drive without links (exFAT/FAT32, a Steam Deck's SD card): the tracks through the file map (as run.py)
        import mod_file_paths
        env = dict(os.environ)
        mod_file_paths.configure(env)
        game = file_map_view(args.game, args.out, content, env)
        args.env_out.write_text(''.join(f'{k}={env[k]}\n' for k in ('BB_MOD_FILE_MAP', 'BB_MOD_FILE_DIRS',
                                                                    'BB_MOD_SOURCE_GAME')), encoding='utf-8')
        print('Mods: game drive without file links: the new tracks are read through the file map', file=sys.stderr)
        print(game)
        return
    print(build_overlay(args.game, args.out, layers, content))


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, TypeError) as error:
        print(f'Mods: {error}', file=sys.stderr)
        sys.exit(1)
