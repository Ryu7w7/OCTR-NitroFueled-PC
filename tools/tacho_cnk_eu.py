#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Makes the European game's (CUSA14876 1.21) copies of the port's own packages (scripts/tacho_cnk/*.zip, made for
the USA game CUSA13795 1.21):

    python tools/tacho_cnk_eu.py <USA game folder> <EU game folder>

For each package it writes scripts/tacho_cnk/<name>-eu.zip, which holds the EU package's mod.json and only the
files the USA package does not have: scripts/tacho_cnk.py puts the two together (eu_package) when the game is the
European one, so the sounds both share are kept once.

Each operation is made again for the EU game:
  - a game file (a new or replaced loose file) is the same;
  - an archive entry whose EU original is the USA one: the same payload, at the EU entry's index;
  - an .igz that is not: the EU original is the USA one with other dependencies (TDEP, and EXNM, which counts in
    them: the EU game has more text tables); the payload gets the EU original's (checked: the USA original with
    them is the EU original);
  - a text table (.lng): the EU game's languages (en, fr, de, it, es, ar; the USA game's en, fr, mx, pt): each one
    the EU game's own with the texts the package adds (Spanish from the Latin American table, the others from the
    English one);
  - an executable patch: tools/port_patch_eu.py.
"""
import hashlib
import json
import re
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'tools'))

from graphics_tab import Archive  # noqa: E402
from igz_file import Igz  # noqa: E402
from builtin_pack import add_texts  # noqa: E402

PACKAGES = ROOT / 'scripts' / 'tacho_cnk'
USA_LANGUAGES, EU_LANGUAGES = ('en', 'fr', 'mx', 'pt'), ('en', 'fr', 'de', 'it', 'es', 'ar')
LNG = re.compile(r'(.*)_([a-z]{2})\.lng$', re.I)
REBASED = ('TDEP', 'EXNM')


def sha(data):
    return hashlib.sha256(data).hexdigest()


class Game:
    """a game folder's archives, read on demand: {archive: {logical path (lower case): index}}"""

    def __init__(self, folder):
        self.folder, self.open = Path(folder), {}

    def archive(self, name):
        if name not in self.open:
            a = Archive(self.folder / 'archives' / name)
            self.open[name] = (a, {a.logical(i).lower(): i for i in range(len(a.names))})
        return self.open[name]

    def entry(self, name, asset):
        a, paths = self.archive(name)
        i = paths.get(asset.lower())
        return (None, None) if i is None else (i, a.read(i))

    def close(self):
        for a, _ in self.open.values():
            a.f.close()


def rebase(data, usa_original, eu_original):
    usa, eu = Igz(usa_original), Igz(eu_original)
    if [f[0] for f in usa.fixups] != [f[0] for f in eu.fixups]:
        raise ValueError('not the same file')
    usa.fixups = [e if e[0] in REBASED else u for u, e in zip(usa.fixups, eu.fixups)]
    if usa.build() != eu_original:
        raise ValueError('the EU file is not the USA one with other dependencies')
    page = Igz(data)
    if [f[0] for f in page.fixups] != [f[0] for f in eu.fixups]:
        raise ValueError('the payload is not that file')
    page.fixups = [e if e[0] in REBASED else p for p, e in zip(page.fixups, eu.fixups)]
    return page.build()


def stub_slot(image, site):
    """the import slot an import stub (jmp [rip + d]) at site jumps through, or None"""
    code = image.at(site, 6)
    return site + 6 + int.from_bytes(code[2:6], 'little', signed=True) if code and code[:2] == bytes((0xff, 0x25)) else None


def signed(data, usa_eboot, eu_eboot):
    """the patch with a Signature on each line without one that writes over the game's code (a hook), so
    tools/port_patch_eu.py finds the place in the EU game (a line without one is code put in free space): the USA
    bytes there; on an import's stub (jmp [rip + d], 16 bytes each), the EU stub through the same import slot
    (the slots are the same in both games, the stubs at other places, and many stubs have the same bytes)"""
    import port_patch_eu
    usa, eu = port_patch_eu.Image(usa_eboot), port_patch_eu.Image(eu_eboot)

    def sign(line):
        if 'Signature=' in line:
            return line
        site = int(re.search(r'Address="(0x[0-9a-fA-F]+)"', line).group(1), 16) - port_patch_eu.EBOOT_BASE
        original = usa.at(site, 32)
        if original is None or not any(original):
            return line
        slot = stub_slot(usa, site)
        if slot is not None:
            near = (site + d for step in range(0, 0x1000, 16) for d in (step, -step))
            eu_site = next((s for s in near if stub_slot(eu, s) == slot), None)
            if eu_site is None:
                raise ValueError(f'{site + port_patch_eu.EBOOT_BASE:#x}: no EU stub for its import')
            original = eu.at(eu_site, 16)
        return line.replace(' Value=', f' Signature="{" ".join(f"{b:02x}" for b in original)}" SignatureOffset="0x0" Value=', 1)

    return re.sub(rb'<Line [^>]*>', lambda m: sign(m.group(0).decode()).encode(), data)


def port_patch(usa_eboot, eu_eboot, data, name):
    with tempfile.TemporaryDirectory() as tmp:
        source, out = Path(tmp) / name, Path(tmp) / 'out'
        source.write_bytes(signed(data, usa_eboot, eu_eboot))
        out.mkdir()
        import port_patch_eu
        port_patch_eu.port(str(usa_eboot), str(eu_eboot), str(out), [str(source)])
        return (out / name).read_bytes()


def eu_package(path, usa, eu, log=print):
    z = zipfile.ZipFile(path)
    manifest = json.loads(z.read('mod.json'))
    usa_files = {f['sha256']: f['file'] for f in manifest['files']}
    payloads = {}          # file name: bytes (the EU package's files that differ)

    def payload(name, data):
        payloads[name] = data
        return name

    def operation(op, group):
        """[EU operations] for op (one of the operations of group: its texts are made together)"""
        if op['kind'] == 'game_file':
            return [op]
        if op['kind'] != 'archive_asset':
            raise ValueError(f'{op["kind"]}: not supported')
        asset, archive = op['asset'], op['archive']
        texts = LNG.match(asset)
        if texts:
            base, lang = texts.group(1), texts.group(2).lower()
            if lang != 'en':
                return []      # the table's languages are made with its English one
            by_lang = {LNG.match(o['asset']).group(2).lower(): o for o in group
                       if o['kind'] == 'archive_asset' and LNG.match(o['asset'])
                       and LNG.match(o['asset']).group(1).lower() == base.lower()}
            out = []
            for language in EU_LANGUAGES:
                target = f'{base}_{language}.lng'
                index, original = eu.entry(archive, target)
                if index is None:
                    raise ValueError(f'{target}: not in the EU {archive}')
                mine = by_lang.get(language)
                if mine and sha(original) == mine['original_sha256']:
                    data = z.read(mine['payload'])
                else:
                    source = by_lang['mx' if language == 'es' and 'mx' in by_lang else 'en']
                    data, count = add_texts(original, z.read(source['payload']))
                    log(f'  {target}: the EU game\'s with {count} texts of {source["asset"]}')
                name = usa_files.get(sha(data)) or payload(f'assets-eu/{sha(data)[:16]}.lng', data)
                out.append({**op, 'asset': target, 'index': index, 'original_sha256': sha(original),
                            'payload': name, 'patched_sha256': sha(data)})
            return out
        index, original = eu.entry(archive, asset)
        if index is None:
            raise ValueError(f'{asset}: not in the EU {archive}')
        if sha(original) == op['original_sha256']:
            return [{**op, 'index': index}]
        if not asset.lower().endswith('.igz'):
            raise ValueError(f'{asset}: another file in the EU game')
        _, usa_original = usa.entry(archive, asset)
        data = rebase(z.read(op['payload']), usa_original, original)
        log(f'  {asset}: the payload with the EU file\'s dependencies')
        return [{**op, 'index': index, 'original_sha256': sha(original),
                 'payload': payload(f'assets-eu/{sha(data)[:16]}.igz', data), 'patched_sha256': sha(data)}]

    def operations(ops):
        return [new for op in ops for new in operation(op, ops)]

    out = dict(manifest)
    out['operations'] = operations(manifest.get('operations', []))
    if 'operationSets' in manifest:
        out['operationSets'] = {k: operations(v) for k, v in manifest['operationSets'].items()}
    compatibility = {k: v for k, v in manifest['compatibility'].items() if k != 'eboot_sha256'}
    out['compatibility'] = compatibility
    usa_eboot, eu_eboot = usa.folder / 'eboot.bin', eu.folder / 'eboot.bin'
    patch_names = {*manifest.get('patches', []),
                   *(p for rule in manifest.get('configuration', {}).values()
                     for names in rule.get('patches', {}).values() for p in names)}
    for name in sorted(patch_names):
        data = port_patch(usa_eboot, eu_eboot, z.read(name), Path(name).name)
        payloads[name] = data
        log(f'  {name}: ported')
    used = {op['payload'] for op in out['operations']} | \
           {op['payload'] for ops in out.get('operationSets', {}).values() for op in ops}
    records = {f['file']: f for f in manifest['files']}
    files = []
    for name in sorted(used | patch_names | {f for f in records if not f.startswith('assets')}):
        if name in payloads:
            files.append({'file': name, 'sha256': sha(payloads[name]), 'bytes': len(payloads[name])})
        else:
            files.append(records[name])
    out['files'] = files
    target = path.with_name(path.stem + '-eu.zip')
    with zipfile.ZipFile(target, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as w:
        w.writestr('mod.json', json.dumps(out, indent=1, ensure_ascii=False))
        for record in files:
            name = record['file']
            if name in payloads:
                w.writestr(name, payloads[name])
            elif name in ('octr-mod.required', 'README.txt'):
                w.writestr(name, z.read(name))
    log(f'{target.name}: {sum(1 for f in files if f["file"] in payloads)} files of its own, '
        f'{target.stat().st_size} bytes, sha256 {sha(target.read_bytes())}')
    return target


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    usa, eu = Game(sys.argv[1]), Game(sys.argv[2])
    try:
        for path in sorted(PACKAGES.glob('*.zip')):
            if not path.stem.endswith('-eu'):
                print(path.name)
                eu_package(path, usa, eu)
    finally:
        usa.close()
        eu.close()


if __name__ == '__main__':
    main()
