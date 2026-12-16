#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A racer archive's voices in an edition's languages (tools/builtin_pack.py).

The game plays a racer's voice sample of the language it runs in, found by its name:
    sound_samples/wavs/VO/<Language>/Racer/<sample>,<bank>,<Language>,48000,40,0,0.igz
A racer made for the USA game has English, French, Mexican_Spanish and Portuguese, so in the European game it was
mute in Spanish, German, Italian and Arabic. Each language an archive does not have gets the samples of another
one (SOURCES); the languages the edition does not have are left out. The samples are named in three places, all
made again: the archive, the sound bank's dependencies and the racer's package (the files the game loads).
"""
import re
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))

from graphics_tab import Archive, write_archive  # noqa: E402
from racer_registry import File  # noqa: E402

VOICES = {'CUSA13795': ('English', 'French', 'Mexican_Spanish', 'Portuguese'),
          'CUSA14876': ('Arabic', 'English', 'French', 'German', 'Italian', 'Spanish')}
SOURCES = {'Spanish': ('Mexican_Spanish', 'English'), 'Mexican_Spanish': ('Spanish', 'English')}
VOICE = re.compile(r'/VO/([A-Za-z_]+)/(.*),\1,(\d+,\d+,\d+,\d+)', re.I)
PAIRS = 0x28        # igStreamingChunkInfo: its files, (type, path) strings: count, +8 size and flags, +0x10 data


def language_of(name):
    found = VOICE.search(name)
    return found.group(1) if found else None


def renamed(name, language):
    """name (a path or a bank's sample name) for another language"""
    old = language_of(name) or name.split(',')[2]
    new = language.lower() if old.islower() else language
    return name.replace(f'/{old}/', f'/{new}/').replace(f',{old},', f',{new},')


def plan(have, languages):
    """{language: the one its samples come from}"""
    out = {}
    for language in languages:
        choices = (language, *SOURCES.get(language, ('English',)))
        out[language] = next((c for c in choices if c in have), None)
        if out[language] is None:
            raise ValueError(f'no voices for {language}')
    return out


def bank(data, sources):
    f = File(data)
    pairs = list(zip(f.depends[0::2], f.depends[1::2]))
    if not any(language_of(path) for _, path in pairs):
        return data
    out = []
    for name, path in pairs:
        language = language_of(path)
        if language is None:
            out.append((name, path))
        out += [(renamed(name, new), renamed(path, new)) for new, old in sources.items() if old == language]
    f.depends = [s for pair in out for s in pair]
    return f.build()


def package(data, sources):
    f = File(data)
    info = f.find('igStreamingChunkInfo')
    count, at = f.u32(info + PAIRS), f.ref(info + PAIRS + 0x10)
    files = [(f.string_at(at + 16 * i), f.string_at(at + 16 * i + 8)) for i in range(count)]
    if not any(language_of(path) for _, path in files):
        return data
    out = []
    for kind, path in files:
        language = language_of(path)
        if language is None:
            out.append((kind, path))
        out += [(kind, renamed(path, new)) for new, old in sources.items() if old.lower() == language]
    new = f.append(b''.join(struct.pack('<QQ', f.string_index(k), f.string_index(p)) for k, p in out))
    old_sites = set(range(at, at + 16 * count, 8))
    f.sites['RSTT'] = [s for s in f.sites['RSTT'] if s not in old_sites]
    f.data[at:at + 16 * count] = bytes(16 * count)
    for i in range(2 * len(out)):
        f.add_site('RSTT', new + 8 * i)
    f.set_u32(info + PAIRS, len(out))
    f.set_u64(info + PAIRS + 8, (f.u64(info + PAIRS + 8) & ~0xFFFFFFFF) | 16 * len(out))
    f.set_u64(info + PAIRS + 0x10, new)
    return f.build()


def localize(data, title, log=print, name=''):
    """a racer archive (bytes) with its voices in the edition's languages; the same bytes when it has no voices or
    has them already"""
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / 'racer.pak'
        path.write_bytes(data)
        archive = Archive(path)
        try:
            files = [(*archive.names[i], archive.infos[i][1], archive.read(i)) for i in range(len(archive.names))]
        finally:
            archive.f.close()
        have = {language_of(logical) for _, logical, _, _ in files} - {None}
        if not have or have == set(VOICES[title]):
            return data
        sources = plan(have, VOICES[title])
        out, last = [], max(o >> 8 for _, _, o, _ in files if o >> 8 != 0xFFFFFF)
        for full, logical, ordinal, content in files:
            language = language_of(logical)
            if language is None:
                low = logical.lower()
                if low.startswith('sounds/banks/'):
                    content = bank(content, sources)
                elif low.endswith('_pkg.igz'):
                    content = package(content, sources)
                out.append((full, logical, ordinal, content))
                continue
            for new, old in sources.items():
                if old == language:
                    if new != old:
                        last += 1
                    place = ordinal if new == old else last << 8 | ordinal & 0xFF
                    out.append((renamed(full, new), renamed(logical, new), place, content))
        target = Path(tmp) / 'out.pak'
        write_archive(target, out, archive)
        log(f'{name}: voices ' + ', '.join(f'{n} (from {o})' if n != o else n for n, o in sources.items()))
        return target.read_bytes()
