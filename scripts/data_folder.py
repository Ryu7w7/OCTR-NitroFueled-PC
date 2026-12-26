#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The portable folder's two parts (Windows, from 1.0.0):

    <folder>\\Crash™ Team Racing Nitro-Fueled.exe   the launcher
    <folder>\\LEEME.txt
    <folder>\\app\\    the program: replaced whole by an update (run.py, bin, python, scripts, ...)
    <folder>\\data\\   the player's: settings, saves, mods, downloads, caches and logs; an update never touches it

Linux already keeps them apart (the AppImage is read-only and its data folder is ~/.local/share/sacredfire).

prepare() runs at every launcher start, before anything reads the settings:
  - a folder unzipped over an older version (everything at the top) gets its player files moved into data\\, and the
    old version's program folders are sent to the Recycle Bin (a player's own file is never deleted: what this module
    does not know stays where it was);
  - a player's file another program holds is tried for some seconds; one that still cannot be moved ends in Busy (exit
    code BUSY), and the launcher does not open: with half of the folder moved the game would start a new save;
  - the program files the last version had and this one does not (app\\files.txt) are deleted;
  - the package's patches (app\\patches) are kept in data\\patches beside the player's own, as on Linux
    (launcher/linux/services.py): a copy the player edited is theirs and stays.

    python scripts/data_folder.py prepare --app <folder>\\app --data <folder>\\data
"""
import argparse
import hashlib
import json
import os
import shutil
import sys
import time
from pathlib import Path

# The player's files and folders at the top of a folder used by 0.9.9 and earlier: they go into data\.
PLAYER_FILES = ('bbport.ini', 'launcher.ini', 'patches.json', 'mods.json', 'ryunet_online.key', 'host_overrides.json',
                'friends_migrated.txt', 'selftest.txt', 'unlocked.txt', 'presence.txt', 'presence_images.txt',
                'track_names.txt', 'content-progress.txt')
PLAYER_PATTERNS = ('last_run*.log', 'ryunet_*.txt')
PLAYER_FOLDERS = ('user', 'mods', 'mod-state', 'content', 'dlc', 'sessions', 'native-shaders', 'out', 'logs', 'perf',
                  'backups', 'ryunet_keys')
STALE = ('bbport.ini.lock', 'launcher.ini.lock')   # locks of a launcher that is not running: made again when needed
# Files the player adds to the program (FSR 4's model files, not included): they follow it into app\.
PROGRAM_ADDITIONS = ('fsr4_shaders',)
# The program of 0.9.9 and earlier, at the top: replaced by app\, so the old copy goes.
OLD_PROGRAM = ('art', 'bin', 'eos', 'gpu', 'lang', 'launcher', 'licenses', 'python', 'scripts', 'shaders',
               'third_party', 'tools', 'patches', 'docs', 'steamgrid', '__pycache__',
               'run.py', 'bbport.default.ini', 'LICENSE', 'VERSION', 'THIRD-PARTY.txt')
# 0.9.9's launcher installs an update only when the package has bin\VERSION and bin\sacredfire.exe at its top
# (launcher/windows/update.inc), so 1.0.0's package carries those two as small stand-ins (make_portable.py COMPAT):
# once the new launcher runs, they go.
COMPAT_MARK = 'compat.txt'
# The ways to play without the launcher that packages before v0.8.5 had: they run the old layout's run.py.
OLD_BATS = ('Jugar sin launcher.bat', 'Jugar CTR Nitro-Fueled.bat', '1-Mergear actualizacion.bat')
# Made again when missing: these never keep the launcher from opening.
REGENERATED = ('out', 'native-shaders', 'perf', 'logs', 'sessions', 'content')
BUSY = 3            # exit code: a file of the player's could not be moved
BUSY_SECONDS = 10   # for the whole move
FILE_LIST = 'files.txt'                  # in app\: the package's files (make_portable.py)
LAST_FILE_LIST = '.program-files.txt'    # in data\: the one of the version that ran last

PATCH_MANIFEST = '.bundled.json'   # launcher/linux/services.py's name: the copies this module manages


class Busy(OSError):
    """Files or folders of the player's that another program holds; nothing of them was lost."""

    def __init__(self, names):
        super().__init__('in use by another program: ' + ', '.join(names))
        self.names = names


def split(app):
    """(top, data) of a program folder named app (the 1.0.0 layout); None for an older layout or a source tree.
    data is data\\ beside it, or RecompLauncher's data folder for this game when it starts the program."""
    app = Path(app).resolve()
    if app.name.lower() != 'app' or not (app / 'run.py').is_file():
        return None
    recomplauncher = os.environ.get('RECOMPLAUNCHER_DATA')
    return app.parent, Path(recomplauncher).resolve() if recomplauncher else app.parent / 'data'


def _sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def _replace(source, target, deadline):
    """os.replace, tried again until the deadline while something holds the file (a cloud folder, an antivirus, the
    old launcher closing)."""
    while True:
        try:
            os.replace(source, target)
            return
        except PermissionError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.25)


def _move(source, target, log, deadline=0.0):
    """source into target; when target is already there, a folder's missing entries only (the newer data wins)."""
    if not target.exists():
        target.parent.mkdir(parents=True, exist_ok=True)
        _replace(source, target, deadline)
        return
    if source.is_dir() and target.is_dir():
        for entry in list(source.iterdir()):
            _move(entry, target / entry.name, log, deadline)
        try:
            source.rmdir()
        except OSError:
            log(f'Data folder: {source} kept (not empty)')
        return
    log(f'Data folder: {source.name} kept at the top (the data folder already has one)')


def _old_version(top):
    """True when the top looks like our own 0.9.9-or-earlier program (its run.py and scripts), so its folders are ours."""
    return (top / 'run.py').is_file() and (top / 'scripts' / 'components.py').is_file()


def _patches_of_the_player(top, app):
    """Patch files at the top patches\\ that are not the package's: the player's own and the mod library's. One named as
    a package's is the old version's copy (the launcher switches patches in patches.json, it never edits them), so
    the new package's copy replaces it."""
    folder = top / 'patches'
    if not folder.is_dir():
        return []
    shipped = {p.name.lower() for p in (app / 'patches').glob('*.xml')}
    return [patch for patch in folder.glob('*.xml') if patch.name.lower() not in shipped]


def recycle(paths, log):
    """Sends paths to the Recycle Bin (Windows), one by one: one in use stays, the others go. Elsewhere they stay."""
    paths = [p for p in paths if p.exists()]
    if not paths or os.name != 'nt':
        return 0
    return sum(_recycle_one(p, log) for p in paths)


def _recycle_one(path, log):
    import ctypes
    from ctypes import wintypes

    class SHFILEOPSTRUCTW(ctypes.Structure):
        _fields_ = [('hwnd', wintypes.HWND), ('wFunc', wintypes.UINT), ('pFrom', wintypes.LPCWSTR),
                    ('pTo', wintypes.LPCWSTR), ('fFlags', ctypes.c_ushort), ('fAnyOperationsAborted', wintypes.BOOL),
                    ('hNameMappings', ctypes.c_void_p), ('lpszProgressTitle', wintypes.LPCWSTR)]
    FO_DELETE, FOF_SILENT, FOF_NOCONFIRMATION, FOF_ALLOWUNDO, FOF_NOERRORUI = 3, 0x4, 0x10, 0x40, 0x400
    op = SHFILEOPSTRUCTW(None, FO_DELETE, str(path.resolve()) + '\0\0', None,
                         FOF_SILENT | FOF_NOCONFIRMATION | FOF_ALLOWUNDO | FOF_NOERRORUI, False, None, None)
    result = ctypes.windll.shell32.SHFileOperationW(ctypes.byref(op))
    if result or op.fAnyOperationsAborted or path.exists():
        log(f'Data folder: {path.name} could not go to the Recycle Bin ({result}); it stays at the top')
        return 0
    return 1


def drop_compat(top, log=print, remove=recycle):
    """Removes the package's stand-ins for 0.9.9's updater (COMPAT_MARK): bin\\ at the top holding only them."""
    folder = Path(top) / 'bin'
    if not (folder / COMPAT_MARK).is_file():
        return False
    if {p.name for p in folder.iterdir()} - {COMPAT_MARK, 'VERSION', 'sacredfire.exe'}:
        return False   # something else in it: an old version's bin, migrate() decides
    return bool(remove([folder], log))


def drop_old_bats(top, log=print, remove=recycle):
    """The .bat files of packages before v0.8.5 (OLD_BATS), when they are still ours: they start a run.py that is not
    there any more."""
    ours = []
    for name in OLD_BATS:
        try:
            text = (Path(top) / name).read_bytes()
        except OSError:
            continue
        if b'%~dp0' in text and (b'run.py' in text or b'merge_update.py' in text):
            ours.append(Path(top) / name)
    return remove(ours, log) if ours else 0


def _listed(path):
    """The paths of a file list, only the ones that stay inside its folder."""
    try:
        lines = Path(path).read_text(encoding='utf-8').splitlines()
    except (OSError, ValueError):
        return []
    return [n for n in (line.strip() for line in lines)
            if n and not n.startswith('/') and ':' not in n and '\\' not in n
            and not any(part in ('', '.', '..') for part in n.split('/'))]


def drop_dropped(app, data, log=print):
    """Deletes from app\\ the files the version that ran last had and this one does not: an update copies the new
    files over the old ones and removes none. Only names of that version's own list: what the player or the port adds
    to app\\ (FSR 4's files, a downloaded part) is in none."""
    app, data = Path(app), Path(data)
    current = _listed(app / FILE_LIST)
    if not current:
        return 0
    seen = data / LAST_FILE_LIST
    here = {n.lower() for n in current}
    gone, kept = 0, []
    for name in _listed(seen):
        if name.lower() in here:
            continue
        path = app / name
        try:
            path.unlink()
            gone += 1
        except FileNotFoundError:
            pass
        except OSError:
            kept.append(name)   # in use: at the next start
            continue
        for compiled in path.parent.glob(f'__pycache__/{path.stem}.cpython-*.pyc') if path.suffix == '.py' else ():
            compiled.unlink(missing_ok=True)
        for folder in path.parents:
            if folder == app:
                break
            try:
                folder.rmdir()   # only when nothing is left in it
            except OSError:
                break
    text = '\n'.join(current + kept) + '\n'
    try:
        same = seen.read_text(encoding='utf-8') == text
    except (OSError, ValueError):
        same = False
    if not same:
        temporary = seen.with_name(seen.name + '.tmp')
        temporary.write_text(text, encoding='utf-8')
        os.replace(temporary, seen)
    if gone:
        log(f'Data folder: {gone} program file(s) the previous version had were deleted')
    return gone


def migrate(top, app, data, log=print, remove=recycle, wait=BUSY_SECONDS):
    """Moves a 0.9.9-or-earlier folder's player files from the top into data\\ and removes its old program.
    Returns the names moved. Busy when one of them could not be: it stays at the top with the old program, and the
    next start goes on from there."""
    top, app, data = Path(top), Path(app), Path(data)
    moved = []
    names = [n for n in PLAYER_FILES + PLAYER_FOLDERS if (top / n).exists()]
    for pattern in PLAYER_PATTERNS:
        names += sorted(p.name for p in top.glob(pattern) if p.name not in names)
    old = _old_version(top)
    player_patches = _patches_of_the_player(top, app) if old else []
    if not names and not old:
        return moved
    data.mkdir(parents=True, exist_ok=True)
    deadline, busy = time.monotonic() + wait, []

    def move(source, target, name):
        try:
            _move(source, target, log, deadline)
            moved.append(name)
        except PermissionError as error:
            log(f'Data folder: {name} could not be moved ({error})')
            if name not in REGENERATED and not name.startswith('last_run'):
                busy.append(name)

    for name in names:
        move(top / name, data / name, name)
    for name in STALE:
        try:
            (top / name).unlink()
        except OSError:
            pass
    for patch in player_patches:
        move(patch, data / 'patches' / patch.name, 'patches/' + patch.name)
    for name in PROGRAM_ADDITIONS:
        if (top / name).exists():
            move(top / name, app / name, name)
    if busy:
        raise Busy(busy)
    if old:
        gone = remove([top / n for n in OLD_PROGRAM], log)
        if gone:
            log(f'Data folder: the old version\'s program ({gone} items) went to the Recycle Bin')
    if moved:
        log(f'Data folder: moved into {data.name}\\: ' + ', '.join(moved))
    return moved


def sync_patches(app, data):
    """The package's patch files in data\\patches (as on Linux): a copy this module made is updated or removed with the
    package; one the player edited, or their own file, stays as it is."""
    app, data = Path(app), Path(data)
    folder = data / 'patches'
    folder.mkdir(parents=True, exist_ok=True)
    manifest = folder / PATCH_MANIFEST
    try:
        managed = json.loads(manifest.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        managed = {}
    if not isinstance(managed, dict):
        managed = {}
    bundled_names = set()
    for patch in (app / 'patches').glob('*.xml'):
        bundled_names.add(patch.name)
        dest = folder / patch.name
        bundled = _sha(patch)
        current = _sha(dest) if dest.exists() else None
        if current is None or current == managed.get(patch.name) or current == bundled:
            if current != bundled:
                temporary = dest.with_suffix('.tmp')
                shutil.copyfile(patch, temporary)
                os.replace(temporary, dest)
            managed[patch.name] = bundled
    for name in [n for n in managed if n not in bundled_names]:   # the package dropped it
        dest = folder / name
        if dest.is_file() and _sha(dest) == managed[name]:
            dest.unlink()   # our copy goes; one the player edited stays, as theirs
        del managed[name]
    temporary = manifest.with_suffix('.tmp')
    temporary.write_text(json.dumps(managed, sort_keys=True), encoding='utf-8')
    os.replace(temporary, manifest)


def prepare(app, data, log=print):
    app, data = Path(app), Path(data)
    data.mkdir(parents=True, exist_ok=True)
    parts = split(app)
    if parts and parts[1].resolve() == data.resolve():
        migrate(parts[0], app, data, log)
        drop_compat(parts[0], log)
        drop_old_bats(parts[0], log)
        drop_dropped(app, data, log)
    sync_patches(app, data)
    return {'ok': True}


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('command', choices=('prepare',))
    p.add_argument('--app', type=Path, required=True)
    p.add_argument('--data', type=Path, required=True)
    a = p.parse_args()
    try:
        prepare(a.app, a.data)
    except Busy as error:
        print(', '.join(error.names))   # the last line: the launcher's message names them
        return BUSY
    except OSError as error:
        print(f'Data folder: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
