"""Read-only mod archive overlays; never materialize copies of game archives.
SPDX-License-Identifier: GPL-2.0-or-later
"""
from pathlib import Path
import json, struct
import archive_patch
import mod_strings
from archive_reader import Archive
from archive_patch import MAX_ARCHIVE_OVERLAYS
from mod_components import payload_bytes, under, safe_path, sha_bytes, plain_path, long_path, replace_bytes


def file_map(game, target, directories, replacements):
    """Map relative guest files directly to validated mod files, with no game view."""
    records=[];seen=[]
    directories=Path(directories);directories.mkdir(parents=True,exist_ok=True)
    for relative,source in replacements:
        relative=relative.as_posix();under(game,relative)
        if under(game,relative).is_dir():raise ValueError('File/directory conflict: '+relative)
        for parent in Path(relative).parents:
            if parent==Path('.'):continue
            if under(game,parent.as_posix()).is_file():raise ValueError('File/directory conflict: '+relative)
        key=relative.casefold()
        if any(key==p or key.startswith(p+'/') or p.startswith(key+'/') for p in seen):
            raise ValueError('Conflicting file redirections: '+relative)
        seen.append(key)
        # The engine opens these with the usual Windows paths, not the library's long_path form.
        source=plain_path(long_path(source).resolve(strict=True))
        if source.is_relative_to(plain_path(Path(game).resolve())):raise ValueError('Replacement must come from mod storage')
        if not long_path(source).is_file():raise ValueError('Mod replacement is not a file: '+relative)
        a=relative.encode('utf-8');b=str(source).encode('utf-8')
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


def compose(game, out, records, base_patches):
    """Append validated mod entries to built-in patches, one patch per guest archive.

    A collision with a built-in entry is an error, never a silently dropped layer. (A mod's
    systemData.igz gets the server's item-box rules over it afterwards: scripts/item_rules.py.)
    Runtime bounds are checked here because its parser would otherwise ignore them.
    """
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
        archive = Archive(path)
        entries = {}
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
                if op['index'] in entries:
                    raise ValueError('Duplicate mod archive entry: ' + op['asset'])
                entries[op['index']] = payload_bytes(op, folder, archive.extract(entry))
            for index, changes in texts.items():
                if index in entries:
                    raise ValueError('Duplicate mod archive entry: ' + archive.files[index]['path'])
                entries[index] = mod_strings.apply(archive.extract(archive.files[index]), changes)
            guest = '/app0/archives/' + name
            for index in sorted(replaced_by_base(archive, made.get(guest), entries)):
                raise ValueError('A mod replaces ' + archive.files[index]['path'] + ', which an OCTR '
                                 'setting also changes; turn that setting or the mod off')
        finally:
            archive.data.close(); archive._file.close()
        if not entries:
            continue
        target = out / (sha_bytes(guest.encode()) + '.bbpatch')
        archive_patch.write_entries_patch(target, path, guest, entries, made.get(guest))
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


def for_launch(game, out, plan_path, base_patches):
    records = json.loads(Path(plan_path).read_text(encoding='utf-8'))
    return compose(game, out, [(r['operation'], r['folder']) for r in records], base_patches)
