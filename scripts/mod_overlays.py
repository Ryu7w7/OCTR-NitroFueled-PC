"""Read-only mod archive overlays; never materialize copies of game archives.
SPDX-License-Identifier: GPL-2.0-or-later
"""
from pathlib import Path
import json, re, struct
import archive_patch
import mod_strings
from archive_reader import Archive
from igz_file import Igz
from archive_patch import MAX_ARCHIVE_OVERLAYS
from tacho_cnk import CNK_ID, LOADOUTS_ID
from mod_components import payload_bytes, under, safe_path, sha_bytes, plain_path, long_path, replace_bytes


def in_game(game, relative):
    """The game folder's path of a relative file, its name validated. The game folder may be the launcher's
    own view (out/mod-game-*), whose files are symbolic links to the real ones when Windows allows them:
    under() would resolve such a link outside the view and refuse it ("Path escapes root", seen 07/12 with
    a mod's memoryconfiguration.igz), so the link is not followed; the launcher made it."""
    return Path(game).joinpath(*safe_path(relative).parts)


def file_map(game, target, directories, replacements):
    """Map relative guest files directly to validated mod files, with no game view."""
    records=[];seen=[]
    directories=long_path(directories);directories.mkdir(parents=True,exist_ok=True)   # a folder stops at 247
    for relative,source in replacements:
        relative=relative.as_posix()
        if in_game(game,relative).is_dir():raise ValueError('File/directory conflict: '+relative)
        for parent in Path(relative).parents:
            if parent==Path('.'):continue
            if in_game(game,parent.as_posix()).is_file():raise ValueError('File/directory conflict: '+relative)
        key=relative.casefold()
        if any(key==p or key.startswith(p+'/') or p.startswith(key+'/') for p in seen):
            raise ValueError('Conflicting file redirections: '+relative)
        seen.append(key)
        # The engine opens these with the usual Windows paths, not the library's long_path form; a path
        # past 259 characters stays in the extended form, which Windows opens whatever its long-path setting.
        source=plain_path(long_path(source).resolve(strict=True))
        if source.is_relative_to(plain_path(Path(game).resolve())):raise ValueError('Replacement must come from mod storage')
        if not long_path(source).is_file():raise ValueError('Mod replacement is not a file: '+relative)
        host=str(long_path(source)) if len(str(source))>259 else str(source)
        a=relative.encode('utf-8');b=host.encode('utf-8')
        if not 0<len(a)<1024 or not 0<len(b)<4096 or b'\0' in a+b:
            raise ValueError('Mod file path exceeds engine limits')
        under(directories,relative).parent.mkdir(parents=True,exist_ok=True)
        records.append(struct.pack('<II',len(a),len(b))+a+b)
    if len(records)>65536:raise ValueError('Too many mod file redirections')
    replace_bytes(target,b'BBFILE01'+struct.pack('<I',len(records))+b''.join(records))




def replaced_by_base(archive, base, indices):
    """Of these entry indices, those the built-in patch base already replaces (its 16-byte
    record ranges, scripts/archive_patch.py)."""
    if base is None:
        return set()
    count = len(archive.files)
    taken = {o for o, d in archive_patch.read(base)[2] if len(d) == 16}
    return {i for i in indices if 0x38 + 4 * count + 16 * i in taken}


def merged(original, base, mod):
    """mod's copy of an asset with what base (a 21:9 or 32:9 layout) changes in original; ValueError when the
    changes have no place in it"""
    from widescreen import runs_over
    if len(original) != len(base):
        raise ValueError('it is replaced whole')
    runs, at = [], 0
    differ = [i for i, (a, b) in enumerate(zip(original, base)) if a != b]
    while at < len(differ):
        end = at
        while end + 1 < len(differ) and differ[end + 1] - differ[end] <= 8:
            end += 1
        lo, hi = differ[at], differ[end] + 1
        runs.append((lo, original[lo:hi].hex(), base[lo:hi].hex()))
        at = end + 1
    return runs_over({'original_sha256': sha_bytes(original), 'runs': runs}, original, mod)


def combined(original, first, second):
    """Two mods' copies of one asset as one, when each changes another part of it; ValueError otherwise"""
    if first == second:
        return first
    if len(first) == len(original):
        return merged(original, first, second)
    return merged(original, second, first)


def compose(game, out, records, base_patches):
    """Append validated mod entries to built-in patches, one patch per guest archive.

    A collision with a built-in entry is an error, never a silently dropped layer. (A mod's
    systemData.igz gets the server's item-box rules over it afterwards: scripts/item_rules.py.)
    Runtime bounds are checked here because its parser would otherwise ignore them.
    """
    from mod_file_paths import resolve
    made = dict(base_patches)
    groups = {}
    for op, folder in records:
        if op['kind'] in ('archive_asset', 'localized_strings'):
            groups.setdefault(op['archive'], []).append((op, Path(folder)))
    out = Path(out); out.mkdir(parents=True, exist_ok=True)
    for name, items in groups.items():
        # The game folder may be the launcher's own view (scripts/mods.py, out/mod-game-*), whose
        # archives are symbolic links to the real ones when Windows allows them (Developer Mode):
        # under() resolves the link outside the view and refuses it ("Path escapes root"). The
        # name is still validated; the link itself was made by the launcher.
        path = Path(game).joinpath(*safe_path('archives/' + name).parts)
        # An archive this copy of the game does not have (update_hub2.pak, as scripts/widescreen.py) is never
        # loaded: there is nothing to change in it. It used to stop the preparation, which left out every one
        # of the port's own packages (no Grand Prix, no new racers) for one icon of that archive.
        if not resolve(path).is_file():
            print(f'OCTR mods: {name} is not in this game: {len(items)} change(s) to it left out', flush=True)
            continue
        archive = Archive(path)
        entries = {}
        own ={op['index'] for op, folder in items if folder.name in (CNK_ID, LOADOUTS_ID)}
        texts = {}  # index -> {(object, field): text} of every package's localized_strings
        try:
            for op, folder in items:
                entry = archive.files[op['index']]
                if entry['path'] != op['asset']:
                    raise ValueError('Archive asset/index mismatch: ' + op['asset'])
                if op['kind'] == 'localized_strings':
                    changes = texts.setdefault(op['index'], {})
                    for obj, fields in op['strings'].items():
                        for field, text in fields.items():
                            if (obj, field) in changes:
                                raise ValueError('Duplicate localized string: ' + obj + ' ' + field)
                            changes[(obj, field)] = text
                    if sha_bytes(archive.extract(entry)) != op['original_sha256']:
                        raise ValueError('Original content checksum mismatch: ' + op['asset'])
                    continue
                original = archive.extract(entry)
                data = payload_bytes(op, folder, original)
                if op['index'] in entries:   # two mods: scripts/mod_content.py clashes() let only these through
                    try:
                        data = combined(original, entries[op['index']], data)
                    except ValueError as error:
                        raise ValueError(f"Duplicate mod archive entry: {op['asset']} ({error})") from error
                entries[op['index']] = data
            for index, changes in texts.items():
                if index in entries:
                    raise ValueError('Duplicate mod archive entry: ' + archive.files[index]['path'])
                entries[index] = mod_strings.apply(archive.extract(archive.files[index]), changes)
            guest = '/app0/archives/' + name
            over = set()
            for index in sorted(replaced_by_base(archive, made.get(guest), entries)):
                # The port's own packages (scripts/tacho_cnk.py): their menus with the layout's changes over them
                # (the track list and the music player, 21:9 and 32:9); without a place for them, the built-in copy.
                if index in own:
                    entry = archive.files[index]
                    base = archive_patch.replaced_entry(path, len(archive.files), index, made[guest])
                    try:
                        entries[index] = merged(archive.extract(entry), base, entries[index])
                        over.add(index)
                    except ValueError as error:
                        print(f"OCTR mods: {entry['path']} stays as the port's own setting left it ({error})", flush=True)
                        del entries[index]
                    continue
                raise ValueError('A mod replaces ' + archive.files[index]['path'] + ', which an OCTR '
                                 'setting also changes; turn that setting or the mod off')
        finally:
            archive.data.close(); archive._file.close()
        if not entries:
            continue
        target = out / (sha_bytes(guest.encode()) + '.bbpatch')
        archive_patch.write_entries_patch(target, path, guest, entries, made.get(guest), override=over)
        _, _, ranges = archive_patch.read(target)
        # src/runtime_file.c: MAX_PATCH_RANGES (2 per replaced entry); the size has no limit, as
        # the engine reads large entries from the file when the game needs them.
        if len(ranges) > 65536:
            raise ValueError('Mod archive overlay exceeds engine limits: ' + name)
        made[guest] = target
    # src/runtime_file.c: MAX_ARCHIVE_PATCHES
    if len(made) > MAX_ARCHIVE_OVERLAYS:
        raise ValueError('Too many archive overlays for the engine: %d of %d' % (len(made), MAX_ARCHIVE_OVERLAYS))
    return made


LANGUAGE = re.compile(r'loosedata/systemdata_[a-z]+\.lng\Z')
UPDATE = re.compile(r'update(\d*)\.pak\Z', re.I)


def update_number(name):
    """1 for update.pak, 2 for update2.pak...; None for any other archive"""
    m = UPDATE.match(name)
    return int(m.group(1) or 1) if m else None


def later_texts(game, out, records, made, log=print):
    """The packages' texts (localized_strings) of the game's looseData/systemData_<language>.lng, also in every
    copy of that file in a later update archive the game loads (scripts/item_rules.py: loaded_copies). A racer
    registration (scripts/racer_registry.py; the port's own content has one) carries the whole file, and the game
    reads the copy of the last archive it loads: without this, a racer's new name would only be in a copy the
    game never reads. The texts go over what each copy holds now, so the registration's own texts stay; a text a
    copy does not have is left out of it, with a message. Returns made with those patches."""
    wanted = {}  # asset (lower case) -> [lowest update archive of its texts, {(object, field): text}]
    for op, _ in records:
        number = update_number(op['archive'])
        if op['kind'] != 'localized_strings' or number is None or not LANGUAGE.match(op['asset'].lower()):
            continue
        first, changes = wanted.setdefault(op['asset'].lower(), [number, {}])
        wanted[op['asset'].lower()][0] = min(first, number)
        for obj, fields in op['strings'].items():
            for field, text in fields.items():
                changes[(obj, field)] = text
    if not wanted:
        return made
    from item_rules import loaded_copies, current
    made = dict(made)
    for name, path in sorted(loaded_copies(game).items(), key=lambda c: update_number(c[0])):
        number = update_number(name)
        if not path.is_file() or not any(number > first for first, _ in wanted.values()):
            continue
        guest = '/app0/archives/' + name
        archive = Archive(path)
        entries = {}
        try:
            for entry in archive.files:
                first, changes = wanted.get(entry['path'].lower(), (None, None))
                if first is None or number <= first:
                    continue
                blob = current(archive, path, entry, made.get(guest))
                have = mod_strings.texts(Igz(blob))
                missing = sorted(k for k in changes if k not in have)
                if missing:
                    log(f"OCTR mods: {name} {entry['path']} has no " + ', '.join(f'{o} {f}' for o, f in missing) +
                        '; those texts stay as it has them')
                entries[entry['index']] = mod_strings.apply(blob, {k: v for k, v in changes.items() if k in have})
        finally:
            archive.data.close(); archive._file.close()
        if not entries:
            continue
        target = Path(out) / (sha_bytes((guest + ' texts').encode()) + '.bbpatch')
        target.parent.mkdir(parents=True, exist_ok=True)
        # override: base may already replace the entry (another feature's copy): the texts go over it
        archive_patch.write_entries_patch(target, path, guest, entries, made.get(guest), override=set(entries))
        made[guest] = target
        log(f'OCTR mods: the texts also in {name} (its copy of ' +
            ', '.join(sorted(archive.files[i]['path'] for i in entries)) + ')')
    if len(made) > MAX_ARCHIVE_OVERLAYS:
        raise ValueError('Too many archive overlays for the engine: %d of %d' % (len(made), MAX_ARCHIVE_OVERLAYS))
    return made


def for_launch(game, out, plan_path, base_patches):
    records = [(r['operation'], r['folder']) for r in json.loads(Path(plan_path).read_text(encoding='utf-8'))]
    return later_texts(game, out, records, compose(game, out, records, base_patches))
