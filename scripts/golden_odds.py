"""How often the golden Wumpa event comes out in a race, while the season event is golden Wumpa.

The game decides it on each level load (the hidden-object manager, 0xfb5f50 in eboot.elf) from the
mode's CHiddenObjectActivationOdds in loosedata/OctaneHiddenObjectGameplayData.igz (update2.pak) and
a rate kept for the session (1 at the start): below _dropRateMinimalThreshold the race has none;
otherwise a draw under the rate brings it, and the rate goes back to _baseDropRate. A race without it
adds _dropRateIncrement. The game's own (0.45, 0.03, 0.59) bring it about one race in seven after
the first, which the official server's settings changed in its day; ours sends none.

This writes the player's copy of that file with other odds (the server's golden_odds, run.py:
BB_GOLDEN_ODDS 'base,increment,threshold', else DEFAULT) as an archive patch keeping the base patch
of the same archive, kept between launches while the archives, the odds and that base are the same.
SPDX-License-Identifier: GPL-2.0-or-later
"""
import hashlib
import json
import struct
from pathlib import Path

import archive_patch
import patches
from archive_reader import Archive
from igz_file import Igz
from mod_file_paths import resolve

ENTRY = 'loosedata/octanehiddenobjectgameplaydata.igz'
ARCHIVES = ('update2.pak', 'update.pak', 'permanent.pak')  # newest first
ODDS_TYPE = 'CHiddenObjectActivationOdds'
BASE, INCREMENT, THRESHOLD = 0x0C, 0x10, 0x14            # _baseDropRate, _dropRateIncrement, _dropRateMinimalThreshold
DEFAULT = (0.75, 0.10, 0.0)   # three races in four, more after each race without it
FORMAT = 1


def say(text):
    print(f'Golden Wumpa: {text}', flush=True)


def chosen_odds(env):
    """(base, increment, threshold) from BB_GOLDEN_ODDS, each 0..1; DEFAULT when absent or wrong."""
    try:
        values = tuple(float(v) for v in env.get('BB_GOLDEN_ODDS', '').split(','))
    except ValueError:
        return DEFAULT
    if len(values) != 3 or not all(0.0 <= v <= 1.0 for v in values):
        return DEFAULT
    return values


def rebuild(blob, odds):
    """The file with the golden Wumpa mode's activation odds set to odds (the only odds object)."""
    g = Igz(blob)
    found = [off for off, kind in g.objects() if kind == ODDS_TYPE]
    if len(found) != 1:
        raise ValueError(f'{len(found)} activation odds in the file, expected one')
    for field, value in zip((BASE, INCREMENT, THRESHOLD), odds):
        struct.pack_into('<f', g.data, found[0] + field, value)
    return g.build()


def prepare(game, out, config, env, base):
    """{guest archive: patch file}; none when the season event is not golden Wumpa."""
    _theme, mode = patches.season_event(patches.read_settings(Path(config)) if config else {}, env)
    if mode != 2:
        return {}
    odds = chosen_odds(env)
    folder = Path(out) / 'golden_odds'
    archives = [resolve(Path(game) / 'archives' / name) for name in ARCHIVES]
    archives = [a for a in archives if a.is_file()]
    stamp = {'format': FORMAT, 'odds': odds,
             'archives': {a.name: [a.stat().st_size, a.stat().st_mtime_ns] for a in archives},
             'base': {g: hashlib.sha256(Path(p).read_bytes()).hexdigest() for g, p in sorted(base.items())}}
    stamp_file = folder / 'stamp.json'
    try:
        made = json.loads(stamp_file.read_text(encoding='utf-8'))
        if made['stamp'] == json.loads(json.dumps(stamp)) and all(Path(p).is_file() for p in made['patches'].values()):
            return {g: Path(p) for g, p in made['patches'].items()}
    except (OSError, ValueError, KeyError):
        pass
    for path in archives:  # the newest copy of the file is the one the game reads
        archive = Archive(path)
        entry = next((f for f in archive.files if f['path'].replace('\\', '/').lower().endswith(ENTRY)), None)
        if entry is None:
            continue
        new = rebuild(bytes(archive.extract(entry)), odds)
        Igz(new)  # it must read back
        folder.mkdir(parents=True, exist_ok=True)
        guest = f'/app0/archives/{path.name}'
        target = folder / (path.stem + '.bbpatch')
        archive_patch.write_entries_patch(target, path, guest, {entry['index']: new}, base.get(guest))
        stamp_file.write_text(json.dumps({'stamp': stamp, 'patches': {guest: str(target)}}), encoding='utf-8')
        say('odds base %.2f, +%.2f a race without it, from %.2f' % odds)
        return {guest: target}
    say('the event data is not in the archives; the game\'s own odds')
    return {}
