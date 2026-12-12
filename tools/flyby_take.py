#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A track's race-intro fly-over made from free camera takes (src/runtime_free_camera.c records them).

    python tools/flyby_take.py --template <track>_flyby.pak --out <new>_flyby.pak
                               --shot TAKE[+TAKE...][@START:END][*SPEED] [--shot ...] [--smooth SECONDS]

One --shot per shot of the template, in the shots' order (shot1 first). A shot is one take, or several played one
after the other (+); @START:END keeps that stretch of it (seconds, either side may be left out); *SPEED plays it
faster (2 = half the time). The template is the track's own fly-over archive: its files are kept, its shots' cameras
and lengths are replaced.

How the game has a fly-over (USA 1.21, every official track): the level's CRaceIntroHudComponentData names the
cutscene, whose archive holds a stage (<name>_stage.igz: a JuiceAnimation per shot, +0x38 its length and +0x40 its
start, in seconds) and a camera per shot (cameras/c_<name>_shotN.igz): a CCutsceneCamera (+0x0c its first place,
+0x18 its first angles in degrees) and a CCameraKeyframeAnimation whose lists (+0x10 times, +0x18 places, +0x20 angles
in radians, +0x28 fields of view) have a key every 1/30 s. The angles are the kart camera's (roll, pitch with positive
down, yaw from +x toward +y; z up), the ones the takes have.
"""
import argparse
import math
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'scripts'))
from graphics_tab import Archive, write_archive  # noqa: E402
from igz_file import Igz  # noqa: E402

RATE = 30


def read_take(path):
    rows = []
    for line in Path(path).read_text(encoding='utf-8').splitlines():
        if line.startswith('#') or not line.strip():
            continue
        v = [float(x) for x in line.split()]
        if len(v) == 7:
            rows.append(v)
    if len(rows) < 2:
        raise SystemExit(f'{path}: no camera in it')
    return rows


def unwrap(rows):
    """yaw (and the others) without the jumps of 2 pi, so keys between two never turn the long way round"""
    for k in (4, 5, 6):
        for i in range(1, len(rows)):
            d = rows[i][k] - rows[i - 1][k]
            rows[i][k] -= round(d / (2 * math.pi)) * 2 * math.pi
    return rows


def shot_rows(spec):
    m = re.fullmatch(r'([^@*]+)(?:@([0-9.]*):([0-9.]*))?(?:\*([0-9.]+))?', spec)
    if not m:
        raise SystemExit(f'--shot {spec!r}: TAKE[+TAKE...][@START:END][*SPEED]')
    rows = []
    for take in m[1].split('+'):
        part = read_take(take)
        t0 = part[0][0]
        base = rows[-1][0] + 1.0 / 60 if rows else 0.0
        rows += [[r[0] - t0 + base] + r[1:] for r in part]
    rows = unwrap(rows)
    start = float(m[2]) if m[2] else rows[0][0]
    end = float(m[3]) if m[3] else rows[-1][0]
    speed = float(m[4]) if m[4] else 1.0
    if not (end > start) or speed <= 0:
        raise SystemExit(f'--shot {spec!r}: an empty stretch')
    return rows, start, end, speed


def sample(rows, t):
    lo, hi = 0, len(rows) - 1
    if t <= rows[0][0]:
        return rows[0][1:]
    if t >= rows[-1][0]:
        return rows[-1][1:]
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if rows[mid][0] <= t:
            lo = mid
        else:
            hi = mid
    a, b = rows[lo], rows[hi]
    f = (t - a[0]) / (b[0] - a[0]) if b[0] > a[0] else 0.0
    return [x + (y - x) * f for x, y in zip(a[1:], b[1:])]


def keys(spec, smooth):
    """[(x, y, z, roll, pitch, yaw)] a key each 1/30 s of the shot"""
    rows, start, end, speed = shot_rows(spec)
    count = max(2, round((end - start) / speed * RATE))
    step = (end - start) / count             # take seconds per key
    sigma = smooth * speed                   # the smoothing in the take's own time
    out = []
    for i in range(count):
        t = start + i * step
        if sigma > 0:
            acc, weight = [0.0] * 6, 0.0
            n = 6
            for j in range(-n, n + 1):
                w = math.exp(-0.5 * (j / 2.0) ** 2)
                s = sample(rows, min(max(t + j * sigma / 2.0, rows[0][0]), rows[-1][0]))
                acc = [a + w * v for a, v in zip(acc, s)]
                weight += w
            out.append([a / weight for a in acc])
        else:
            out.append(sample(rows, t))
    return out


def set_list(z, obj, values, width):
    """A list object's data replaced (added at the end of the file: the old one stays, unused)"""
    raw = b''.join(struct.pack(f'<{width}f', *v) if width > 1 else struct.pack('<f', v) for v in values)
    at = z.append(raw, align=16)
    z.set_u32(obj + 0x0c, len(values))
    z.set_u32(obj + 0x10, len(values))
    z.set_u32(obj + 0x18, len(raw))
    z.set_u64(obj + 0x20, at)


def camera_file(blob, frames):
    z = Igz(blob)
    objs = dict((t, o) for o, t in z.objects() if t in ('CCutsceneCamera', 'CCameraKeyframeAnimation'))
    cam, anim = objs['CCutsceneCamera'], objs['CCameraKeyframeAnimation']
    times, places, angles, fovs = (z.u64(anim + off) & 0xffffffff for off in (0x10, 0x18, 0x20, 0x28))
    fov_list = z.u64(fovs + 0x20) & 0xffffffff
    fov = struct.unpack_from('<f', z.data, fov_list)[0]
    # The template's camera keeps its first key at +0x0c (Baku's has Gingerbread Joyride's, which it was made from)
    if not 0.1 < fov < 3.0 or z.u32(places + 0x0c) != z.u32(angles + 0x0c) or z.u32(times + 0x0c) != z.u32(places + 0x0c):
        raise SystemExit('a camera of the template is not laid out as expected (its lists)')
    set_list(z, times, [i / RATE for i in range(len(frames))], 1)
    set_list(z, places, [f[0:3] for f in frames], 3)
    set_list(z, angles, [f[3:6] for f in frames], 3)
    set_list(z, fovs, [fov] * len(frames), 1)
    struct.pack_into('<3f', z.data, cam + 0x0c, *frames[0][0:3])
    struct.pack_into('<3f', z.data, cam + 0x18, *(math.degrees(a) for a in frames[0][3:6]))
    return z.build()


def stage_file(blob, lengths):
    z = Igz(blob)
    shots = {}
    for off, t in z.objects():
        if t == 'JuiceAnimation':
            m = re.search(r'_shot(\d+)$', z.string_at(off + 0x28))
            if m:
                shots[int(m[1])] = off
    if sorted(shots) != list(range(1, len(lengths) + 1)):
        raise SystemExit(f'the template has shots {sorted(shots)}, {len(lengths)} given')
    start = 0.0
    for n in sorted(shots):
        struct.pack_into('<f', z.data, shots[n] + 0x38, lengths[n - 1])
        struct.pack_into('<f', z.data, shots[n] + 0x40, start)
        start += lengths[n - 1]
    return z.build(), start


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--template', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--shot', action='append', required=True)
    ap.add_argument('--smooth', type=float, default=0.08, help='seconds of smoothing (0: the take as it is)')
    ap.add_argument('--cutscene', help="the cutscene's name, when it is not the archive's (t927_bakuxmas_flyby)")
    a = ap.parse_args()
    template = Archive(Path(a.template))
    try:
        names = [template.logical(i) for i in range(len(template.names))]
        # The archive's own cutscene (Baku's also carries Gingerbread Joyride's, which it was made from)
        cutscene = (a.cutscene or Path(a.template).stem).lower()
        stages = [i for i, n in enumerate(names) if n.lower().endswith(f'/{cutscene}/{cutscene}_stage.igz')]
        if len(stages) != 1:
            raise SystemExit(f'no stage of {cutscene} in {a.template}: '
                             + ', '.join(n for n in names if n.lower().endswith('_stage.igz')))
        folder = names[stages[0]].rsplit('/', 1)[0]
        frames = [keys(spec, a.smooth) for spec in a.shot]
        lengths = [len(f) / RATE for f in frames]
        files = []
        replaced = 0
        for i, (full, logical) in enumerate(template.names):
            data = template.read(i)
            name = names[i]
            if i == stages[0]:
                data, total = stage_file(data, lengths)
                replaced += 1
            else:
                m = re.fullmatch(re.escape(folder) + r'/cameras/c_.*_shot(\d+)\.igz', name, re.I)
                if m:
                    n = int(m[1])
                    if n > len(frames):
                        raise SystemExit(f'{name}: no --shot for it')
                    data = camera_file(data, frames[n - 1])
                    replaced += 1
            ordinal = template.infos[i][1] & ~0xff
            files.append((full, logical, ordinal, data))
        if replaced != len(frames) + 1:
            raise SystemExit(f'{replaced - 1} cameras of {folder} replaced, {len(frames)} shots given')
        out = Path(a.out)
        out.parent.mkdir(parents=True, exist_ok=True)
        write_archive(out, files, template)
    finally:
        template.f.close()
    print(f'{out}: {folder.rsplit("/", 1)[-1]}, {len(frames)} shots: '
          + ', '.join(f'{x:.2f} s' for x in lengths) + f' ({total:.2f} s)')


if __name__ == '__main__':
    main()
