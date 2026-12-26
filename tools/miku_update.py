#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Miku's later versions (6.3 on), as her author sends them: files for drivermiku.pak, her outfits' archives, update4.pak
and update2.pak, with the rows for the lists of what the game loads, and a manifest.json that says the file each one was
made from.

    python tools/miku_update.py --pack <octr-content-<edition>-<x.y.z>.zip> --miku <her package.zip>
                                --version <x.y.z> --out <package.zip> [--over <sha256> ...]

Runs after tools/miku_kumi.py on the port's content package of either edition. A file goes in only in the place of the
very one it was made from; one that is there already is left, and anything else stops it (it would undo a change of ours).
--over names a file of the package that the new one may take the place of all the same: compared by hand and found to be
in it (her 7.0 animations were made from the first ones and carry what 6.3 changed). The lists are the edition's own with
the missing rows added: the author's are the USA ones.
"""
import argparse
import json
import re
import shutil
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))

from miku_kumi import BEFORE, PERMANENT, RACER, RACER_LIST, UPDATE, file_sha, rows, sha, with_files, with_rows  # noqa: E402
from graphics_tab import Archive  # noqa: E402
from racer_registry import File  # noqa: E402

EDITED = 'update2.pak'          # the game's own archive, changed file by file
BANK = 'sounds/banks/vehicle/veh_common_powerups_bank.igz'


def archive_of(folder):
    """the archive a folder of her package is for; None: no archive's"""
    if re.fullmatch(r'(cutscene)?drivermiku(_outfit_\w+)?\.pak', folder):
        return 'archives/' + folder
    return {'update4.pak': UPDATE, 'update2.pak': EDITED}.get(folder)


class Miku:
    """files: {archive: {path: (bytes, the sha256 of the file it was made from, or None)}}; rows: the permanent list's"""
    def __init__(self, path):
        self.files, self.rows = {}, []
        with zipfile.ZipFile(path) as z:
            for a in json.loads(z.read('manifest.json'))['assets']:
                data = z.read(a['path'])
                if sha(data) != a['sha256']:
                    raise ValueError(f'{a["path"]}: not the file of its manifest')
                folder, name = a['path'].split('/', 1) if '/' in a['path'] else ('', a['path'])
                if folder == 'update2.pak_8158':
                    self.rows += [tuple(line.split('\t')) for line in data.decode('utf-8-sig').splitlines()
                                  if line.strip() and not line.startswith('#')]
                elif archive_of(folder) and not name.endswith('.txt'):
                    self.files.setdefault(archive_of(folder), {})[name] = data, a['base_sha256']
        self.files.get(RACER, {}).pop(RACER_LIST, None)


def wanted(files, have, over=()):
    """{path: bytes} of the files that are missing in an archive; have: {path in lower case: sha256}; over: the sha256
    of files that may go although the new one was made from another"""
    out = {}
    for path, (data, base) in files.items():
        now = have.get(path.lower())
        if now == sha(data):
            continue
        if now != base and now not in over:
            raise ValueError(f'{path}: made from another file than the package has ({now})')
        out[path] = data
    return out


def merged(data, new):
    """the permanent list with the rows that it lacks: the sounds before their bank, the rest before her effects"""
    there = {p for _k, p in rows(File(data))[0]}
    for sounds, before in ((True, BANK), (False, BEFORE[PERMANENT])):
        missing = [(k, p) for k, p in new if (k == 'sound_sample') == sounds and p not in there]
        if missing:
            data = with_rows(data, missing, before)
    return data


def write_pack(z, manifest, made, version, out, log=print):
    """the package z with another version number and the files made anew (made: {its name there: path})"""
    manifest['version'] = version
    used = {op['payload'] for op in manifest['operations']}
    sizes = {f['file']: f for f in manifest['files']}
    manifest['files'] = [sizes['octr-mod.required']] + [
        {'file': n, 'sha256': n[7:], 'bytes': made[n].stat().st_size} if n in made else sizes[n] for n in sorted(used)]
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as o:
        o.writestr('octr-mod.required', z.read('octr-mod.required'))
        o.writestr('mod.json', json.dumps(manifest, indent=1, ensure_ascii=False))
        for n in sorted(used):
            if n in made:
                o.write(made[n], n)
            else:
                with z.open(n) as src, o.open(n, 'w', force_zip64=True) as dst:
                    shutil.copyfileobj(src, dst, 1 << 20)
    log(f'{out.name}: {len(manifest["operations"])} operations, {out.stat().st_size} bytes, sha256 {file_sha(out)}')


def build(pack, miku_zip, version, out, log=print, over=()):
    miku = Miku(miku_zip)
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(pack) as z, tempfile.TemporaryDirectory() as tmp:
        manifest = json.loads(z.read('mod.json'))
        done, made = set(), {}
        edits = {p.lower(): p for p in miku.files.get(EDITED, {})}
        whole = set(miku.files) - {EDITED}
        for n, op in enumerate(manifest['operations']):
            path = Path(tmp) / str(n)
            if op['kind'] == 'archive_asset':
                name = op['asset']
                if name.lower() in edits and (op.get('target') or op.get('archive')) == EDITED:
                    key = edits[name.lower()]
                    new = wanted({key: miku.files[EDITED][key]}, {name.lower(): op['patched_sha256']}, over)
                    if new:
                        path.write_bytes(new[key])
                elif name == PERMANENT and miku.rows:
                    old = z.read(op['payload'])
                    new = merged(old, miku.rows)
                    if new != old:
                        path.write_bytes(new)
                else:
                    continue
                done.add(name.lower())
            elif op['target'] in whole:
                name = op['target']
                with z.open(op['payload']) as src, path.open('wb') as dst:
                    shutil.copyfileobj(src, dst, 1 << 20)
                archive = Archive(path)
                try:
                    have = {archive.logical(i).lower(): sha(archive.read(i)) for i in range(len(archive.names))}
                finally:
                    archive.f.close()
                new = wanted(miku.files[name], have, over)
                done.add(name)
                if not new:
                    path.unlink()
                    continue
                with_files(path, new, log, name, name != UPDATE)
            else:
                continue
            if path.exists():
                log(f'changed: {name}')
                h = file_sha(path)
                made['assets/' + h] = path
                op['payload'], op['patched_sha256'] = 'assets/' + h, h
        missing = {*whole, *edits, *([PERMANENT.lower()] if miku.rows else [])} - done
        if missing:
            raise ValueError(f'{pack}: without {sorted(missing)}')
        write_pack(z, manifest, made, version, out, log)
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ('--pack', '--miku', '--version', '--out'):
        p.add_argument(name, required=True)
    p.add_argument('--over', action='append', default=[])
    a = p.parse_args()
    build(a.pack, a.miku, a.version, a.out, over=a.over)


if __name__ == '__main__':
    main()
