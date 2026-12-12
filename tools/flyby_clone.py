"""A race-intro flyby archive copied under another track's name (a custom track built on a stock one gets an intro
of its own, to fill with tools/flyby_take.py).

    python tools/flyby_clone.py SOURCE.pak OUT.pak OLD NEW
    e.g. t114_sewer_speedway_flyby.pak t929_neo_bowser_city_flyby.pak T114_Sewer_Speedway t929_neo_bowser_city

Every file's names and every string inside its IGZ files have OLD (any case) replaced by NEW. The cutscene files
keep a 32-bit FNV-1a of some of their names next to them (of the name as written or lower-cased): each one of a
renamed string is recomputed, wherever it appears in the file. Files that are not IGZ v10 (sound streams, the bolt
points) keep their bytes; only their names change.

    python tools/flyby_clone.py --level LEVEL.pak OLD NEW [FLYBY.pak...]         (patched in place)

The track's own level then has to load it: its level file (maps/.../<level>.igz, whose dependencies name the flyby
archives and packages) and its level package (packages/generated/maps/.../<level>_pkg.igz) get OLD renamed to NEW,
only where it names a flyby (OLD_Flyby..., OLD/OLD_Flyby...): a track built on a stock one keeps the rest of what
it takes from it. The two files are appended uncompressed after the archive's end and their entries pointed there;
every other entry stays byte for byte.

A level archive that carries copies of OLD's flyby files (Neo Bowser City's: Sewer Speedway's 62) gets them swapped
for the FLYBY archives' files, renamed: a custom level loads its intro's package from its own archive (Baku
Christmas carries its intro in both, the level archive and its own flyby archives, and plays it; with the files in
the flyby archives only, Neo Bowser City's level loaded without one, 11/12). The entries keep their places in the
data; their hashes, the index's order and the names table are rewritten (the names table appended at the end).
"""
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
from graphics_tab import SECTOR, Archive, fnv1a, write_archive  # noqa: E402
from igz_file import Igz  # noqa: E402


def fnv(text, lower):
    h = 0x811C9DC5
    for c in (text.lower() if lower else text).encode('utf-8'):
        h = ((h ^ c) * 0x01000193) & 0xFFFFFFFF
    return h


def renamed(blob, pattern, new):
    """(the IGZ with what pattern matches renamed NEW, hashes changed), or (blob, None) when it is not an IGZ v10
    file."""
    try:
        z = Igz(blob)
    except (ValueError, KeyError):   # KeyError: no string table (the bolt points)
        return blob, None
    swaps = {}

    def rename(s):
        t = pattern.sub(new, s)
        if t != s:
            for lower in (False, True):
                a, b = fnv(s, lower), fnv(t, lower)
                if swaps.get(a, b) != b:
                    raise SystemExit(f'two renamed strings share the hash {a:#x}')
                swaps[a] = b
        return t

    z.strings = [rename(s) for s in z.strings]
    # TDEP: the files this one depends on, a (name, path) pair each, plain zero-ended strings, then zeros
    for f in z.fixups:
        if f[0] == 'TDEP':
            _tag, count, start, raw, _length = f
            names = raw.split(b'\0')[:2 * count]
            packed = b''.join(s + b'\0' for s in names)
            if raw[:len(packed)] != packed or raw[len(packed):].strip(b'\0'):
                raise SystemExit('a dependency list not laid out as expected')
            extra = len(raw) - len(packed)   # the padding the file had (at times past the next multiple of 4)
            raw = b''.join(rename(s.decode('utf-8')).encode('utf-8') + b'\0' for s in names) + bytes(extra)
            raw += bytes(-(start + len(raw)) % 4)
            f[3], f[4] = raw, start + len(raw)
    hashes = 0
    for at in range(0, len(z.data) - 3, 4):
        v = z.u32(at)
        if v in swaps:
            z.set_u32(at, swaps[v])
            hashes += 1
    return z.build(), hashes


def level(path, old, new):
    flyby = re.compile(re.escape(old) + r'(?=(/' + re.escape(old) + r')?_flyby)', re.I)
    archive = Archive(path)
    try:
        count = len(archive.names)
        wanted = [i for i, (_full, logical) in enumerate(archive.names)
                  if re.search(r'(^maps/.*/([^/]+)/\2\.igz|^packages/generated/maps/.*/([^/]+)/\3_pkg\.igz)$', logical, re.I)]
        changes = []
        for i in wanted:
            blob = archive.read(i)
            data, hashes = renamed(blob, flyby, new)
            if data != blob:
                changes.append((i, archive.names[i][1], data, hashes))
    finally:
        archive.f.close()
    if not changes:
        raise SystemExit(f'{path}: no flyby of {old} named in its level files')
    with open(path, 'r+b') as f:
        f.seek(0, 2)
        end = f.tell()
        for i, logical, data, hashes in changes:
            at = (end + SECTOR - 1) // SECTOR * SECTOR
            f.seek(end)
            f.write(b'\0' * (at - end) + data)
            end = at + len(data)
            info = 0x38 + 4 * count + 16 * i
            f.seek(info)
            _offset, ordinal, _size, _block = struct.unpack('<IiIi', f.read(16))
            f.seek(info)
            f.write(struct.pack('<IiIi', at & 0xFFFFFFFF, (ordinal & ~0xFF) | (at >> 32), len(data), -1))
            print(f'{logical}: flyby names renamed, {hashes} name hashes changed')


def carry(path, flybys, old, new):
    """The level archive's copies of OLD's flyby files become the FLYBY archives' files (see the top)."""
    back = re.compile(re.escape(new), re.I)
    incoming = {}
    for flyby in flybys:
        a = Archive(flyby)
        try:
            for i, (full, logical) in enumerate(a.names):
                incoming[back.sub(old, logical).lower()] = (full, logical, a.read(i))
        finally:
            a.f.close()
    with open(path, 'r+b') as f:
        head = list(struct.unpack('<IIIIIIIIIIQII', f.read(0x38)))
        count, divider, name_off, name_size = head[3], head[5], head[10], head[11]
        hashes = list(struct.unpack(f'<{count}I', f.read(4 * count)))
        infos = [f.read(16) for _ in range(count)]
        f.seek(name_off)
        names = f.read(name_size)
        records = []
        for i in range(count):
            o = struct.unpack_from('<i', names, 4 * i)[0]
            end = names.index(b'\0', o)
            end2 = names.index(b'\0', end + 1)
            records.append([names[o:end].decode('utf-8'), names[end + 1:end2].decode('utf-8'),
                            names[end2 + 1:end2 + 5]])
        f.seek(0, 2)
        end = f.tell()
        swapped = 0
        for i, record in enumerate(records):
            key = (record[1] or record[0]).replace('\\', '/').lower()
            if key not in incoming:
                continue
            full, logical, data = incoming.pop(key)
            at = (end + SECTOR - 1) // SECTOR * SECTOR
            f.seek(end)
            f.write(b'\0' * (at - end) + data)
            end = at + len(data)
            _offset, ordinal, _size, _block = struct.unpack('<IiIi', infos[i])
            infos[i] = struct.pack('<IiIi', at & 0xFFFFFFFF, (ordinal & ~0xFF) | (at >> 32), len(data), -1)
            hashes[i] = fnv1a(logical)
            record[0], record[1] = full, logical
            swapped += 1
        if incoming:
            raise SystemExit(f'{path}: no copy of {sorted(incoming)[:3]}... in it')
        order = sorted(range(count), key=lambda i: hashes[i])
        if len({hashes[i] for i in order}) != count:
            raise SystemExit('two entries with the same name hash')
        table = bytearray(4 * count)
        for k, i in enumerate(order):
            struct.pack_into('<i', table, 4 * k, len(table))
            full, logical, tail = records[i]
            table += full.encode('utf-8') + b'\0' + logical.encode('utf-8') + b'\0' + tail
        at = (end + SECTOR - 1) // SECTOR * SECTOR
        f.seek(end)
        f.write(b'\0' * (at - end) + table)
        head[6] = max(head[6], max(abs(k - hashes[i] // divider) for k, i in enumerate(order)) + 1)
        head[10], head[11] = at, len(table)
        f.seek(0)
        f.write(struct.pack('<IIIIIIIIIIQII', *head))
        f.write(struct.pack(f'<{count}I', *(hashes[i] for i in order)))
        f.write(b''.join(infos[i] for i in order))
    print(f'{path}: {swapped} copies of {old}\'s flyby files swapped for {new}\'s')


def main():
    if len(sys.argv) >= 5 and sys.argv[1] == '--level':
        level(Path(sys.argv[2]), sys.argv[3], sys.argv[4])
        if len(sys.argv) > 5:
            carry(Path(sys.argv[2]), [Path(p) for p in sys.argv[5:]], sys.argv[3], sys.argv[4])
        return
    if len(sys.argv) != 5:
        raise SystemExit(__doc__)
    source, out, old, new = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], sys.argv[4]
    pattern = re.compile(re.escape(old), re.I)
    archive = Archive(source)
    files, kept, hashes = [], 0, 0
    try:
        for i, (full, logical) in enumerate(archive.names):
            data, n = renamed(archive.read(i), pattern, new)
            if n is None:
                kept += 1
            else:
                hashes += n
            files.append((pattern.sub(new, full), pattern.sub(new, logical), archive.infos[i][1] & ~0xff, data))
        out.parent.mkdir(parents=True, exist_ok=True)
        write_archive(out, files, archive)
    finally:
        archive.f.close()
    left = [f[1] for f in files if pattern.search(f[1])]
    if left:
        raise SystemExit(f'names still with {old}: {left}')
    print(f'{out}: {len(files)} files ({kept} kept as they are), {hashes} name hashes changed')


if __name__ == '__main__':
    main()
