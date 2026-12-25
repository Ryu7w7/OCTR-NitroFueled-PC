#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Kumi-Kumi: Miku's mask with a face of its own, in races (under water too) and on the winner's podium, and the fix
that gives her podium its sounds and effects.

    python tools/miku_kumi.py --pack <octr-content-<edition>-<x.y.z>.zip> --kumi <KumiKumi-OCTR-Integration.zip>
                              --version <x.y.z> --out <package.zip>

The last step of the port's content package, after tools/builtin_pack.py: it takes that package of either edition and
changes only Miku's files, so nothing else has to be made again.
  - archives/update4.pak: the mask's model, material and pictures, and the effects ctr_pwrup_mik_aku* (tools/miku_look.py)
    that show them.
  - archives/drivermiku.pak: the podium's two effects, and behavior_events/Drivers/DriverMiku_combat.igz. Its event lists
    are found by the name of the racer's behaviour file beside them: they said DriverMiku and the file is DriverMiku01,
    so until 1.5.7 no sound nor effect of her podium was ever played. Every racer of the game has the two names equal.
  - The lists of what the game loads, where a file goes before the ones that use it: permanent_pkg.igz (an edit of the
    game's own) and DriverMiku_pkg.igz. Each edition has its own (the European ones hold more voices), so the rows are
    added to them and the files that came with the mask are not used.
"""
import argparse
import hashlib
import json
import shutil
import struct
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'tools'))

from graphics_tab import Archive, fnv1a, write_archive  # noqa: E402
from racer_registry import File  # noqa: E402

UPDATE, RACER = 'archives/update4.pak', 'archives/drivermiku.pak'
PERMANENT = 'packages/generated/packageXmls/permanent_pkg.igz'
RACER_LIST = 'packages/generated/characters/DriverMiku_pkg.igz'
COMBAT = 'behavior_events/Drivers/DriverMiku_combat.igz'
BEHAVIOUR = 'DriverMiku01'
# the row of each list that the new ones go before: the first of her effects, and the racer's effects shared with the rest
BEFORE = {PERMANENT: 'vfx/ctr/share/ctr_pwrup_mik_aku_sub_c.igz',
          RACER_LIST: 'vfx/ctr/share/ctr_kart_hurt_state_electrified_beam.igz'}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def file_sha(path):
    with open(path, 'rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def rows(f):
    """([(kind, path)], the list's object) of a package list"""
    info = f.find('igStreamingChunkInfo')
    count, at = f.u64(info + 0x28), f.ref(info + 0x38)
    if (f.u64(info + 0x30) & 0xFFFFFFFF) != 16 * count:
        raise ValueError('not a package list as in 1.21')
    return [(f.strings[f.u64(at + 16 * i)], f.strings[f.u64(at + 16 * i + 8)]) for i in range(count)], info


def with_rows(data, new, before):
    """a package list with the new rows just before the one of that path"""
    f = File(data)
    old, info = rows(f)
    paths = [p for _k, p in old]
    if set(paths) & {p for _k, p in new}:
        raise ValueError('the package has Kumi-Kumi already')
    place = paths.index(before)
    listed = old[:place] + list(new) + old[place:]
    block = f.append(b''.join(struct.pack('<QQ', f.string_index(k), f.string_index(p)) for k, p in listed))
    for i in range(2 * len(listed)):
        f.add_site('RSTT', block + 8 * i)
    f.set_u64(info + 0x28, len(listed))
    f.set_u64(info + 0x30, (f.u64(info + 0x30) & ~0xFFFFFFFF) | 16 * len(listed))
    f.set_u64(info + 0x38, block)
    return f.build()


def event_names(data):
    """the names of the behaviour files that the racer's event lists belong to"""
    f = File(data)
    return {f.strings[space & 0x7FFFFFFF] for _name, space in f.named if space >> 31}


class Kumi:
    """the mask's files: {archive: {path: bytes}}, and the rows of the two lists"""
    def __init__(self, path):
        with zipfile.ZipFile(path) as z:
            name = next(n for n in z.namelist() if n.endswith('manifest_integracion.json'))
            manifest, folder = json.loads(z.read(name)), name.rsplit('/', 1)[0] + '/' if '/' in name else ''
            self.files = {UPDATE: {}, RACER: {}}
            for a in manifest['assets']:
                data = z.read(folder + a['zip_path'])
                if sha(data) != a['sha256']:
                    raise ValueError(f'{a["zip_path"]}: not the file of its manifest')
                self.files[a['target_pak']][a['pak_path']] = data
        self.files[RACER].pop(RACER_LIST)
        self.rows = {PERMANENT: [(r['kind'], r['path']) for r in manifest['permanent_pkg_filas_a_agregar']],
                     RACER_LIST: [(r['kind'], r['path']) for r in manifest['DriverMiku_pkg_filas_a_agregar']]}
        shipped = {p.lower() for files in self.files.values() for p in files}
        missing = {p for new in self.rows.values() for _k, p in new} - shipped
        if missing:
            raise ValueError(f'{sorted(missing)}: listed, not in the package')
        if event_names(self.files[RACER][COMBAT]) != {BEHAVIOUR}:
            raise ValueError(f'{COMBAT}: not of {BEHAVIOUR}')


def with_files(path, files, log, name, numbered):
    """an archive (a file, written again) with files replaced or added; numbered: the new ones go on from its last
    ordinal, else they are in the order of their names, as a registration's (scripts/racer_registry.py)"""
    archive = Archive(path)
    try:
        entries = [[*archive.names[i], archive.infos[i][1], archive.read(i)] for i in range(len(archive.names))]
    finally:
        archive.f.close()
    # what the archive's full names have before the path, if anything
    prefix = entries[0][0][:-len(entries[0][1])]
    left = {p.lower(): (p, d) for p, d in files.items()}
    replaced = 0
    for e in entries:
        if e[1].lower() in left:
            e[3] = left.pop(e[1].lower())[1]
            replaced += 1
    last = max(e[2] >> 8 for e in entries if e[2] >> 8 != 0xFFFFFF)
    entries += [[prefix + p, p, last + 1 + i << 8, d] for i, (p, d) in enumerate(left.values())]
    if not numbered:
        entries.sort(key=lambda e: fnv1a(e[1]))
        for i, e in enumerate(entries):
            e[2] = i << 8
    write_archive(path, [tuple(e) for e in entries], archive)
    log(f'{name}: {replaced} files replaced, {len(left)} new, {len(entries)} in all')


def read_entry(path, wanted):
    archive = Archive(path)
    try:
        return next(archive.read(i) for i in range(len(archive.names)) if archive.logical(i).lower() == wanted.lower())
    finally:
        archive.f.close()


def build(pack, kumi_zip, version, out, log=print):
    kumi = Kumi(kumi_zip)
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(pack) as z, tempfile.TemporaryDirectory() as tmp:
        manifest = json.loads(z.read('mod.json'))
        done, made = set(), {}
        for op in manifest['operations']:
            what = op['asset'] if op['kind'] == 'archive_asset' else op['target']
            if what not in (UPDATE, RACER, PERMANENT):
                continue
            path = Path(tmp) / what.rsplit('/', 1)[1]
            with z.open(op['payload']) as src, path.open('wb') as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
            if what == PERMANENT:
                path.write_bytes(with_rows(path.read_bytes(), kumi.rows[PERMANENT], BEFORE[PERMANENT]))
            else:
                files = dict(kumi.files[what])
                if what == RACER:
                    files[RACER_LIST] = with_rows(read_entry(path, RACER_LIST), kumi.rows[RACER_LIST], BEFORE[RACER_LIST])
                with_files(path, files, log, what, what == RACER)
            new = file_sha(path)
            made['assets/' + new] = path
            op['payload'], op['patched_sha256'] = 'assets/' + new, new
            done.add(what)
        if done != {UPDATE, RACER, PERMANENT}:
            raise ValueError(f'{pack}: not the content with Miku\'s mask ({sorted(done)})')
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
                    with z.open(n) as src, o.open(n, 'w') as dst:
                        shutil.copyfileobj(src, dst, 1 << 20)
    log(f'{out.name}: {len(manifest["operations"])} operations, {out.stat().st_size} bytes, sha256 {file_sha(out)}')
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ('--pack', '--kumi', '--version', '--out'):
        p.add_argument(name, required=True)
    a = p.parse_args()
    build(a.pack, a.kumi, a.version, a.out)


if __name__ == '__main__':
    main()
