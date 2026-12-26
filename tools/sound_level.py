#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Turns a sound of the game down without encoding it again: the gain that every granule of its MPEG layer III frames
says (global_gain, 1.5 dB a step) is lowered. Sizes, lengths and loops stay, and it goes back up the same way.

    python tools/sound_level.py SOUND STEPS OUT          one .igz or .snd file; STEPS below 0: louder
    python tools/sound_level.py --pack <octr-content.zip> --version <x.y.z> --out <package.zip>
                                --change archives/drivermiku.pak sound_samples/wavs/VO/ =-17 [--change ...]
                                                         the sounds of its archives whose path has the second word:
                                                         STEPS, or =LUFS to bring the loudest 400 ms of each one down
                                                         to that (measured with ffmpeg; none is made louder)

How loud the port's own sounds should be (LUFS, with the volume that their bank plays them at taken into account; as
they are in their files, at the volume of the game's own bank): a racer's lines, -17 in their loudest 400 ms (the game's
19 racers: -18.2 to -16.4); a race's song, -14 as a whole (its 30 tracks: -14.9 to -13.6); a mask's song, -13 (-14.4 to
-12.0), and the copy of it that is heard from the other racers, -18 (-20.0 to -17.4).
"""
import argparse
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
STEP_DB = 1.505      # 2 ** (1/4)
MPEG = 11            # FSB5's codec number
KBPS = {3: (0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320),
        2: (0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160)}
HZ = {3: (44100, 48000, 32000), 2: (22050, 24000, 16000), 0: (11025, 12000, 8000)}


def frame_length(data, at):
    """the bytes of the layer III frame at `at`; 0: there is none"""
    if at + 4 > len(data) or data[at] != 0xFF or data[at + 1] & 0xE6 != 0xE2:
        return 0
    version, rate, hz = data[at + 1] >> 3 & 3, data[at + 2] >> 4, data[at + 2] >> 2 & 3
    if version == 1 or rate in (0, 15) or hz == 3:
        return 0
    return (144 if version == 3 else 72) * 1000 * KBPS[3 if version == 3 else 2][rate] // HZ[version][hz] + (data[at + 2] >> 1 & 1)


def sound_data(data):
    """[(start, end)] of the MPEG data of each FSB5 sound in a file (a changed .igz may keep the old one before its own)"""
    found, at = [], data.find(b'FSB5')
    while at >= 0:
        version, count, headers, names, size, codec = struct.unpack_from('<6I', data, at + 4)
        if (version, count) != (1, 1) or codec != MPEG:
            raise ValueError(f'FSB5 version {version}, {count} sounds, codec {codec}: only one MPEG sound')
        start = at + 60 + headers + names
        if start + size > len(data):
            raise ValueError('the sound goes on past the end of the file')
        found.append((start, start + size))
        at = data.find(b'FSB5', start + size)
    if not found:
        raise ValueError('no FSB5 sound')
    return found


def gain_bits(data, at):
    """where each global_gain (8 bits) of the frame at `at` starts, in bits from there, with its granule's size field"""
    first, mono = data[at + 1] >> 3 & 3 == 3, data[at + 3] >> 6 == 3
    if not data[at + 1] & 1:
        raise ValueError('frames with a checksum')     # none in the game or in the mods so far
    channels = 1 if mono else 2
    side, block, granules = ((18 if mono else 20), 59, 2) if first else ((9 if mono else 10), 63, 1)
    return [32 + side + block * i for i in range(granules * channels)]


def bits(data, base, first, count):
    at = base * 8 + first
    value = int.from_bytes(data[at >> 3:(at + count + 7) >> 3], 'big')
    return value >> (-(at + count) % 8) & (1 << count) - 1


def set_byte(data, base, first, value):
    at = base * 8 + first
    old, shift = int.from_bytes(data[at >> 3:(at >> 3) + 2], 'big'), 8 - at % 8
    data[at >> 3:(at >> 3) + 2] = (old & ~(0xFF << shift) | value << shift).to_bytes(2, 'big')


def lower(data, steps):
    """the file with its sound STEPS x 1.5 dB down"""
    out = bytearray(data)
    for start, end in sound_data(data):
        at, frames = start, 0
        while at < end:
            size = frame_length(data, at)
            if not size:
                if data[at]:
                    raise ValueError(f'not a frame at {at}')
                at += 1                                # the frames are filled up with zeros
                continue
            for block in gain_bits(data, at):
                if bits(data, at, block, 12):          # part2_3_length: 0 in a silent granule
                    set_byte(out, at, block + 21, max(0, min(255, bits(data, at, block + 21, 8) - steps)))
            at += size
            frames += 1
        if not frames:
            raise ValueError('no frames')
    return bytes(out)


def frames(data):
    """the MPEG frames of the last sound in a file (the one a changed .igz plays), one after another"""
    at, end = sound_data(data)[-1]
    while at < end:
        size = frame_length(data, at)
        if size:
            yield bytes(data[at:at + size])
        at += size or 1


def loudest(data, ffmpeg='ffmpeg'):
    """LUFS of the loudest 400 ms of a sound of one or two channels"""
    out = subprocess.run([ffmpeg, '-v', 'error', '-nostdin', '-f', 'mp3', '-i', '-', '-af', 'apad=pad_dur=0.5,ebur128=metadata=1,'
                          'ametadata=mode=print:key=lavfi.r128.M:file=-', '-f', 'null', '-'],
                         input=b''.join(frames(data)), capture_output=True, check=True).stdout.decode('ascii', 'replace')
    return max(float(v) for v in re.findall(r'lavfi\.r128\.M=(\S+)', out))


def steps_for(data, steps, ffmpeg='ffmpeg'):
    """a number of steps as it is, or those that bring a sound down to =LUFS"""
    if not str(steps).startswith('='):
        return int(steps)
    return max(0, round((loudest(data, ffmpeg) - float(str(steps)[1:])) / STEP_DB))


def lower_pack(pack, changes, version, out, log=print, ffmpeg='ffmpeg'):
    """the port's content package with sounds of its archives turned down: changes is [(archive, files, steps)], files a
    regular expression for the paths in it. A sound is lowered once, by the first change that names it."""
    sys.path.insert(0, str(ROOT / 'tools'))
    from miku_update import UPDATE, Archive, file_sha, with_files, write_pack
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(pack) as z, tempfile.TemporaryDirectory() as tmp:
        manifest, made = json.loads(z.read('mod.json')), {}
        for name in dict.fromkeys(archive for archive, _files, _steps in changes):
            op = next(op for op in manifest['operations'] if op.get('target') == name and op['kind'] != 'archive_asset')
            path = Path(tmp) / Path(name).name
            with z.open(op['payload']) as src, path.open('wb') as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
            source, new = Archive(path), {}
            try:
                paths = {source.logical(i): i for i in range(len(source.names))}
                for _archive, files, steps in (c for c in changes if c[0] == name):
                    found = [p for p in paths if p not in new and re.search(files, p, re.I)]
                    if not found:
                        raise ValueError(f'{name}: no {files}')
                    down = {}
                    for p in found:
                        data = source.read(paths[p])
                        if data not in down:           # the same sound in each language
                            n = steps_for(data, steps, ffmpeg)
                            down[data] = n, lower(data, n)
                        new[p] = down[data][1]
                    by = sorted({n for n, _data in down.values()})
                    log(f'{name}: {len(found)} sounds {" / ".join(f"{n * STEP_DB:.1f}" for n in by)} dB down ({files})')
            finally:
                source.f.close()
            with_files(path, new, log, name, name != UPDATE)     # its own order, as tools/miku_update.py
            op['patched_sha256'] = file_sha(path)
            op['payload'] = 'assets/' + op['patched_sha256']
            made[op['payload']] = path
        write_pack(z, manifest, made, version, out, log)
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('sound', nargs='?', type=Path)
    p.add_argument('steps', nargs='?', type=int)
    p.add_argument('target', nargs='?', type=Path)
    p.add_argument('--change', nargs=3, action='append', default=[], metavar=('ARCHIVE', 'FILES', 'STEPS'))
    for name in ('--pack', '--version', '--out'):
        p.add_argument(name)
    p.add_argument('--ffmpeg', default='ffmpeg')
    a = p.parse_args()
    if a.pack and a.change and a.version and a.out:
        lower_pack(a.pack, a.change, a.version, a.out, ffmpeg=a.ffmpeg)
    elif a.target and not a.pack:
        a.target.write_bytes(lower(a.sound.read_bytes(), a.steps))
    else:
        p.error('SOUND STEPS OUT, or --pack with --change, --version and --out')


if __name__ == '__main__':
    main()
