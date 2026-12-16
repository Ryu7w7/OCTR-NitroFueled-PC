#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The final-lap jingle of scripts/tacho_cnk/cnk-restored-tacho.zip over a quieter race music, as the game's own:

    python tools/tacho_cnk_final_lap.py             (then tools/tacho_cnk_eu.py, and the digests in scripts/online_content.py)

The game's jingles (mus_cmn_race_final_lap and its _LEGACY) name at +0x50 the effect that turns the rest of the music
down while they play, DSP_OVERRIDE_Music_FinalLap of music_loaded_bank. The Nitro Kart tracks' copies that play in
their place (mus_cnk_race_final_lap, in each track's MUS_*_bank) had none: both were heard at once, at full volume."""
import hashlib
import json
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))

from racer_registry import File  # noqa: E402

PACKAGE = ROOT / 'scripts' / 'tacho_cnk' / 'cnk-restored-tacho.zip'
JINGLES = ('mus_cnk_race_final_lap', 'mus_cnk_race_final_lap_LEGACY')
EFFECT, BANK = 'DSP_OVERRIDE_Music_FinalLap', 'music_loaded_bank'
OVERRIDE = 0x50


def with_blocks(f):
    """the file with the blocks of references to other files' objects (EXNM and RHND), empty when it had none, in the
    game's order: EXNM after the types, RHND after the other lists of places"""
    for tag, after in (('EXNM', 'MTSZ'), ('RHND', 'RPID')):
        if tag not in [x[0] for x in f.fixups]:
            at = [x[0] for x in f.fixups].index(after) + 1
            f.fixups.insert(at, [tag, 0, 16, b'', 16])
    f.sites.setdefault('RHND', [])


def ducked(bank):
    """a track's bank with the effect on its final-lap jingles; None when they have it"""
    f = File(bank)
    sounds = {n: o for n, o in f.roots()[2] if n in JINGLES and f.typed[o] == 'CSound'}
    if len(sounds) != 2:
        raise ValueError('not a track\'s bank with the two jingles')
    changed = False
    for o in sounds.values():
        if o + OVERRIDE in f.sites.get('RHND', []):
            continue
        with_blocks(f)
        f.set_u32(o + OVERRIDE, f.handle_of(EFFECT, BANK, True))
        f.add_site('RHND', o + OVERRIDE)
        changed = True
    if BANK not in f.depends[0::2]:
        f.depends += [BANK, f'sounds:/banks/{BANK}.igz']
    return f.build() if changed else None


def main():
    with zipfile.ZipFile(PACKAGE) as z:
        infos = z.infolist()
        data = {i.filename: z.read(i) for i in infos}
    manifest = json.loads(data['mod.json'])
    files = {f['file']: f for f in manifest['files']}
    count = 0
    for op in manifest['operationSets']['race-music']:
        if op['kind'] == 'archive_asset' and '/MUS/MUS_T' in op['asset']:
            new = ducked(data[op['payload']])
            if new:
                digest = hashlib.sha256(new).hexdigest()
                data[op['payload']], op['patched_sha256'] = new, digest
                record = files[op['payload']]
                record['sha256'] = digest
                for key in ('bytes', 'size'):
                    if key in record:
                        record[key] = len(new)
                count += 1
    if not count:
        print('nothing to change')
        return
    version = manifest['version'].split('.')
    manifest['version'] = '.'.join([*version[:-1], str(int(version[-1]) + 1)])
    data['mod.json'] = (json.dumps(manifest, indent=1, ensure_ascii=False) + '\n').encode('utf-8')
    partial = PACKAGE.with_suffix('.part')
    with zipfile.ZipFile(partial, 'w') as out:
        for info in infos:
            new = zipfile.ZipInfo(info.filename, info.date_time)
            new.compress_type, new.external_attr = info.compress_type, info.external_attr
            out.writestr(new, data[info.filename])
    partial.replace(PACKAGE)
    print(f'{count} tracks, version {manifest["version"]}, mod.json {hashlib.sha256(data["mod.json"]).hexdigest()}')


if __name__ == '__main__':
    main()
