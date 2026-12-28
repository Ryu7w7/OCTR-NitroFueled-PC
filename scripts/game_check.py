#!/usr/bin/env python3
"""The game files this port runs, keyed on the executable's loaded image.

Profile: Crash Team Racing Nitro-Fueled CUSA13795 with the 1.21 update merged in. The check
compares the loaded executable image, whose hash is the same whatever tool dumped it (the SELF
headers around it differ). BB_SKIP_GAME_CHECK=1 skips it. bbport's Bloodborne profile was removed
on 2026-10-09.

Two builds of the 1.21 update exist: the one rebuilt for firmware 5.05 (sdk_ver=05050000 in
param.sfo; the image in SUPPORTED, which the port was developed on) and the original one for
firmware 6.72+. Same game, different executable. A 1.21 executable that is not a known old one is
accepted as `variant='6.72+'`: patches.py finds its patch sites by signature instead of address,
and the log says it is the less-tested build.

Experimental: the European edition (CUSA14876) is accepted by title, untested
(variant='experimental'), except with its base game's executable, which has none of the 1.21 code
the port hooks and stops at start. It has its own executable, so the community patches (written
for CUSA13795 1.21 addresses) are not applied; the signed render patches apply where found.
"""
import hashlib
import os
import struct
import sys
from pathlib import Path

# image sha256 -> profile. `name` is what the runtime and the GPU menu read (BB_GAME_PROFILE);
# `modules` are the sce_module PRXs link_modules.py links natively; `patches` says whether
# patches.py has a patch file for it.
SUPPORTED = {
    '2f2115893ac6656925d20a0221f118cff398fbd754cb9c10154451411dbcf8e6': dict(
        name='ctr', title='CUSA13795', version='01.21', game='Crash Team Racing Nitro-Fueled', update='CUSA13795-patch',
        modules=('libc.prx', 'libSceFios2.prx', 'libSceNpToolkit2.prx'), patches=True),
}
BY_TITLE = {p['title']: p for p in SUPPORTED.values()}
# Editions accepted by title at any version, whatever their executable (untested).
EXPERIMENTAL = {
    'CUSA14876': dict(
        name='ctr', title='CUSA14876', version='01.21', game='Crash Team Racing Nitro-Fueled (EU)', update='CUSA14876-patch',
        modules=('libc.prx', 'libSceFios2.prx', 'libSceNpToolkit2.prx'), patches=False),
}
# Images that are known NOT to be 1.21: the base game's executable (1.00). With a 1.21 param.sfo
# these mean the update's eboot.bin was not copied in.
OLD_IMAGES = {
    'a9cdc80f2170624e08bdddab128fc9cdaf5c71aa90c00fc669d830e366ba6833': '01.00',
    'da391ad520838261ec4421636afd4bd1d178ee63623333b035e42fc219f1f855': '01.00',  # CUSA14876
}
# The 1.21 update's own archives: the menus, the track lists and the texts. The game reads them one after another until
# one is missing, and the port adds its tracks to their lists.
UPDATE_ARCHIVES = ('update.pak', 'update2.pak')
SUPPORTED_TITLE = 'CUSA13795'
SUPPORTED_VERSION = '01.21'
SUPPORTED_IMAGE = '2f2115893ac6656925d20a0221f118cff398fbd754cb9c10154451411dbcf8e6'


def image_sha256(game):
    """The SHA-256 of eboot.bin's loaded image (its loadable segments at their addresses)."""
    from prepare import parse_self, span  # same directory
    elf, header, ph, _segments, _missing = parse_self((Path(game) / 'eboot.bin').read_bytes())
    loads = [p for p in ph if p['type'] in (1, 0x61000010)]
    image = bytearray(max(p['vaddr'] + p['memsz'] for p in loads))
    for p in loads:
        image[p['vaddr']:p['vaddr'] + p['filesz']] = span(elf, p['offset'], p['filesz'])
    return hashlib.sha256(image).hexdigest()


def profile(game, image_hash=None):
    """The profile dict for a supported game folder, else None (BB_SKIP_GAME_CHECK=1: a profile
    guessed from param.sfo's TITLE_ID when one exists, so run.sh can still branch)."""
    try:
        image_hash = image_hash or image_sha256(game)
    except (OSError, ValueError, IndexError, StopIteration, KeyError):
        image_hash = None
    if image_hash in SUPPORTED:
        return dict(SUPPORTED[image_hash], variant='5.05')
    info = sfo_info(game)
    if info.get('TITLE_ID') in EXPERIMENTAL and problem(game, image_hash) is None:
        return dict(EXPERIMENTAL[info['TITLE_ID']], version=info.get('APP_VER', '?'), variant='experimental')
    if image_hash and problem(game, image_hash) is None and os.environ.get('BB_SKIP_GAME_CHECK') != '1':
        info = sfo_info(game)
        return dict(BY_TITLE[info['TITLE_ID']], variant='6.72+')
    if os.environ.get('BB_SKIP_GAME_CHECK') != '1':
        return None
    from prepare import sfo
    try:
        info = sfo((Path(game) / 'sce_sys/param.sfo').read_bytes())
    except (OSError, ValueError, IndexError):
        return None
    return BY_TITLE.get(info.get('TITLE_ID'))


def sfo_info(game):
    from prepare import sfo
    try:
        return sfo((Path(game) / 'sce_sys/param.sfo').read_bytes())
    except (OSError, ValueError, IndexError):
        return {}


def split_layout(game):
    """True for a PS4 PKG Tool dump (the files in Image0, sce_sys in Sc0) that was not flattened,
    including one fixed by hand only as far as eboot.bin and param.sfo."""
    game = Path(game)
    return (game / 'Image0/eboot.bin').is_file() and not (game / 'sce_module').is_dir()


def damaged_archives(game):
    """The archives/*.pak (IGA) files whose file-name table is all zeros. An extractor that
    inflates the package's compressed PFS blocks only partly (LibOrbisPkg's PFSCReader on .NET Core
    and later: one DeflateStream.Read per 64 KiB block) leaves zeros at the ends of blocks; where
    they land on an archive's name table the game cannot find its files, and with loosefiles.pak
    (localizationData.igz) it stops at start with a read of address 0x20 (code 3)."""
    damaged = []
    # The same stop at start when the file is not there at all (a dump extracted only in part)
    if any((Path(game) / 'archives').glob('*.pak')) and not (Path(game) / 'archives' / 'loosefiles.pak').is_file():
        damaged.append('loosefiles.pak')
    for path in sorted((Path(game) / 'archives').glob('*.pak')):
        try:
            with open(path, 'rb') as f:
                header = f.read(0x38)
                if len(header) < 0x38 or header[:4] != b'IGA\x1a':
                    continue
                offset, size = struct.unpack_from('<I', header, 0x28)[0], struct.unpack_from('<I', header, 0x30)[0]
                if not size:
                    continue
                f.seek(offset)
                names = f.read(size)
        except OSError:
            continue
        if len(names) == size and not any(names):
            damaged.append(path.name)
    return damaged


def missing_archives(game):
    """The 1.21 update's archives that a game folder with the update's executable does not have: a copy that left out the
    biggest ones (update2.pak has 7 GB, more than a FAT32 drive takes). Two players of v0.9.10 only read that the game
    "could not add its tracks" (25/12)."""
    folder = Path(game) / 'archives'
    if not any(folder.glob('*.pak')):
        return []
    return [name for name in UPDATE_ARCHIVES if not (folder / name).is_file()]


def empty_archives(game):
    """The archives/*.pak of 0 bytes (a copy cut short). The game may start without them, but whatever reads every
    archive (the port's own content, Itemless) is left out, so the launch says their names."""
    out = []
    for path in sorted((Path(game) / 'archives').glob('*.pak')):
        try:
            if not path.stat().st_size:
                out.append(path.name)
        except OSError:
            continue
    return out


def empty_message(names):
    return (f'WARNING: empty game files (0 bytes) in the archives folder: {", ".join(names[:10])}'
            f'{", ..." if len(names) > 10 else ""}. Copy them again from your dump: without them the new tracks, '
            'karts and modes may be missing.')


def problem(game, image_hash=None):
    """None for a supported game, else (kind, title, version): kind is 'missing_update' (base
    game or an older update), 'wrong_eboot' (param.sfo names the supported update, eboot.bin is
    another version), 'split_layout' (Image0 + Sc0 not flattened), 'other_title' (another edition, region or game),
    'unreadable', 'missing_archives' (the update's executable without its archives) or 'damaged_archives' (archives with
    zeroed name tables: a bad extraction)."""
    if os.environ.get('BB_SKIP_GAME_CHECK') == '1':
        return None
    if split_layout(game):
        return 'split_layout', '?', '?'
    from prepare import sfo
    try:
        info = sfo((Path(game) / 'sce_sys/param.sfo').read_bytes())
    except (OSError, ValueError, IndexError):
        info = {}
    title, version = info.get('TITLE_ID', '?'), info.get('APP_VER', '?')
    if title in EXPERIMENTAL:
        try:
            old = (image_hash or image_sha256(game)) in OLD_IMAGES
        except (OSError, ValueError, IndexError, StopIteration, KeyError):
            old = False
        if not old:
            if version == EXPERIMENTAL[title]['version'] and missing_archives(game):
                return 'missing_archives', title, version
            return None
        return ('wrong_eboot' if version == EXPERIMENTAL[title]['version'] else 'missing_update'), title, version
    try:
        image_hash = image_hash or image_sha256(game)
    except (OSError, ValueError, IndexError, StopIteration, KeyError):
        return 'unreadable', title, version
    if image_hash not in SUPPORTED:
        if title not in BY_TITLE:
            return 'other_title', title, version
        if version != BY_TITLE[title]['version']:
            return 'missing_update', title, version
        if image_hash in OLD_IMAGES:
            return 'wrong_eboot', title, version
        # otherwise another 1.21 build (6.72+): accepted, see the module docstring
    if damaged_archives(game):
        return 'damaged_archives', title, version
    if missing_archives(game):
        return 'missing_archives', title, version
    return None


def missing_message(names):
    files = ', '.join(names)
    return (f'The game folder does not have the whole 1.21 update. Missing in its "archives" folder: {files}.\n'
            'Copy them from the dumped 1.21 update into the game\'s "archives" folder. update2.pak has 7 GB: a drive in FAT32 '
            'cannot hold it (use NTFS or exFAT), and the copy needs free space.\n'
            f'La carpeta del juego no tiene completa la actualización 1.21. Falta en su carpeta "archives": {files}.\n'
            'Cópialos de tu dump de la actualización 1.21 a la carpeta "archives" del juego. update2.pak pesa 7 GB: en un '
            'disco FAT32 no cabe (usa NTFS o exFAT) y hace falta espacio libre.')


def explain(kind, title, version):
    """What is wrong and what to do, for the log (English)."""
    found = f'Found {title} version {version} (sce_sys/param.sfo).'
    p = BY_TITLE.get(title) or EXPERIMENTAL.get(title) or BY_TITLE[SUPPORTED_TITLE]
    supported = ', '.join(f"{q['game']} {q['title']} {q['version']}" for q in SUPPORTED.values())
    return {
        'missing_update': f"{found} The port needs the {p['version']} update merged into the game folder: copy "
                          f"everything from the dumped {p['version']} update (e.g. {p['update']}) into the "
                          'game folder, replacing files (eboot.bin and sce_sys too).',
        'wrong_eboot': f"{found} param.sfo is from {p['version']} but eboot.bin is not: copy eboot.bin from "
                       f"the dumped {p['version']} update into the game folder, replacing the old one.",
        'other_title': f'{found} Supported: {supported}; other editions and regions have a different executable.',
        'split_layout': 'The game folder has the PS4 PKG Tool layout (Image0 and Sc0): choose it in the '
                        'launcher and press "Prepare the game", or copy everything in Image0 to the game folder '
                        'and everything in Sc0 to its sce_sys folder.',
        'unreadable': f'{found} eboot.bin could not be read as a decrypted PS4 executable: dump '
                      'the game and its update again.',
        'missing_archives': f'{found} The update\'s archives are not all there.',
        'damaged_archives': f'{found} Some archives/*.pak files have their file-name table filled with zeros, '
                            'so the game cannot find its files (it would stop at start with code 3). The '
                            'package was extracted badly: extract the game and its update again with another '
                            'tool, or with a LibOrbisPkg/PkgTool build that reads every compressed PFS block '
                            'completely, then merge them again.',
    }[kind]


if __name__ == '__main__':
    # game_check.py GAME_DIR: prints the profile name (run.sh branches on it), or fails with the reason.
    # game_check.py --info GAME_DIR: prints "TITLE_ID APP_VER" (run.sh passes them to patches.py).
    args = sys.argv[1:]
    if args[:1] == ['--info']:
        info = sfo_info(Path(args[1]) if len(args) > 1 else Path('.'))
        print(info.get('TITLE_ID', SUPPORTED_TITLE), info.get('APP_VER', SUPPORTED_VERSION))
        sys.exit()
    game = Path(args[0]) if args else Path('.')
    found = problem(game)
    if found:
        message = 'Unsupported game files: ' + explain(*found)
        if found[0] == 'damaged_archives':
            damaged = damaged_archives(game)
            message += f' Damaged ({len(damaged)}): ' + ', '.join(damaged[:10]) + (', ...' if len(damaged) > 10 else '')
        if found[0] == 'missing_archives':
            message = missing_message(missing_archives(game))
        sys.exit(message)
    empty = empty_archives(game)
    if empty:
        print(empty_message(empty), file=sys.stderr)   # stdout is only the profile
    p = profile(game)
    print(p['name'] if p else 'unknown')

