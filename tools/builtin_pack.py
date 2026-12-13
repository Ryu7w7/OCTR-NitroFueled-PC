#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Builds the port's own content package (scripts/builtin_content.py) from OCTR mod packages, one per edition.

    python tools/builtin_pack.py --base <pack.zip> --racer <racer.zip> [--racer ...] --game <the game folder>
                                 --id <package id> --version <x.y.z> --out <package.zip>

The base package's racer registration (its archives/updateN.pak: systemData, character listing, texts) is the
registration of the result; each racer package's new racers are added to it (scripts/racer_registry.py), with
their texts, portraits and HUD materials, so one update archive holds them all and nothing is lost to the
launcher's merge of mods that each ship a whole registration.

The game folder decides the edition (USA CUSA13795 / EU CUSA14876, both 1.21):
  - the texts go in that edition's languages: a language the packages do not have is the game's own file with
    the new texts added (Spanish from the Latin American texts when there are any, the others from English);
  - the base package's edits of the game's own archive entries (archive_asset) are made again for that
    edition's entries (their place and original content differ), with the merged registration where the edit
    was the registration; its edits of the game's .lng texts are not: the texts are in the registration, and the
    game's own .lng entries are never replaced whole (game_texts_kept), so player mods can rename racers;
  - a racer's voices are in that edition's languages (tools/racer_voices.py).
With a Grand Prix season its menus are the Grand Prix's again (tools/gp_menu.py). With a song, Miku's mask is Aku Aku
with her own music, and every other mask is the game's (tools/miku_mask.py).
More country flags go after the game's kart stickers (tools/extra_flags.py).
"""
import argparse
import bisect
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

import racer_registry as rr  # noqa: E402
from graphics_tab import Archive  # noqa: E402
from racer_registry import Copier, File  # noqa: E402
import gp_menu  # noqa: E402
import gp_season  # noqa: E402
import extra_flags  # noqa: E402
import miku_mask  # noqa: E402
import pit_stop  # noqa: E402
import skin_portraits  # noqa: E402
import racer_voices  # noqa: E402

EDITIONS = {'CUSA13795': ('en', 'fr', 'mx', 'pt'), 'CUSA14876': ('en', 'fr', 'de', 'it', 'es', 'ar')}
LNG = 'looseData/systemData_{}.lng'
ICONS = 'materialinstances/ui/customizationicons_materials.igz'
# outfits of the racer packages left out of the content (12/10: of Miku's nine, only Default, Project Diva and Christmas):
# the racer's skin list loses them (its CRacerDriverData +0x98), and their archives (driver<racer>_outfit_<outfit>_*.pak)
# are not shipped
DROPPED_OUTFITS = {'Miku': ('V6', 'Supreme', 'Leoneed', 'Sakura', 'Snow', 'Racing')}
SKIN_LIST = 0x98


def drop_outfits(system, dropped, log=print):
    """systemData.igz without the dropped outfits in their racers' skin lists"""
    f = rr.File(system)
    named = dict(f.roots()[2])
    names = {o: n for n, o in named.items()}
    for racer, outfits in dropped.items():
        driver = named[f'SystemData_availableDrivers_{racer}']
        skins = f.ref(driver + SKIN_LIST)
        if f.typed.get(skins) != 'CDriverSkinDataList':
            raise ValueError(f'{racer}: no skin list')
        data = f.ref(skins + 0x20)
        count = f.u32(skins + 0xC)
        gone = {f'Skin_{racer}_{o}' for o in outfits}
        listed = [names.get(f.ref(data + 8 * i)) for i in range(count)]
        if not gone <= set(listed):
            raise ValueError(f'{racer}: outfits not in the skin list: {sorted(gone - set(listed))}')
        kept = [f.u64(data + 8 * i) for i in range(count) if listed[i] not in gone]
        for i, value in enumerate(kept):
            f.set_u64(data + 8 * i, value)
        f.set_u32(skins + 0xC, len(kept))
        log(f'{racer}: {len(kept)} outfits kept, {len(gone)} left out')
    return f.build()


def dropped_archive(target, dropped):
    """whether target is an archive of a dropped outfit"""
    return any(re.fullmatch(rf'archives/driver{r}_outfit_{o}_[a-z_]+\.pak', target, re.I)
               for r, outfits in dropped.items() for o in outfits)
REQUIRED = b'OCTR Mod Package 2\n'


def sha(data):
    return hashlib.sha256(data).hexdigest()


def game_texts_kept(operations):
    """ValueError when an operation replaces one of the game's own looseData/systemData_<language>.lng whole. The
    content's texts go in its registration; a whole game .lng would leave out every player mod that renames a racer
    (scripts/mod_packages.py: a mod that touches the port's own content's entries is not launched)."""
    whole = [op['archive'] + ':' + op['asset'] for op in operations
             if op['kind'] == 'archive_asset' and rr.LANGUAGE.match(op['asset'])]
    if whole:
        raise ValueError('the content would replace the game\'s texts whole: ' + ', '.join(whole) +
                         '; its texts belong in its registration (racer_registry)')


def text_key(f, o):
    return f.handle(f.u32(o + 0x18)), f.handle(f.u32(o + 0x20))


def add_texts(target, source):
    """target's .lng with every text of source it does not have"""
    ls, lt = File(source), File(target)
    have = {text_key(lt, o) for o in lt.items(lt.find('igLocalizedStringDataList'))}
    copier = Copier(ls, lt)
    texts = [copier.object(o) for o in ls.items(ls.find('igLocalizedStringDataList')) if text_key(ls, o) not in have]
    if not texts:
        return target, 0
    lt.grow(lt.find('igLocalizedStringDataList'), texts)
    return lt.build(), len(texts)


def add_materials(target, source, log=print):
    """target (a materials file) with the materials of source it does not have: each one is a run of bytes, from its
    object to the end of the last one it reaches after it (its texture), which also refers to the states all of them
    share, at the same place in both files (both are the game's file with materials added)"""
    s, t = File(source), File(target)
    have = {n for n, _ in t.roots()[2]}
    named = s.roots()[2]

    def end_of(off):
        end, todo, seen = off, [off], set()
        while todo:
            at = todo.pop()
            if at in seen or at < off:
                continue
            seen.add(at)
            # data without a type: up to the next object
            size = s.size(at) if at in s.typed else s.starts[bisect.bisect(s.starts, at)] - at
            end = max(end, at + s.size(at)) if at in s.typed else end
            todo += [s.ref(site) for tag, site in s.sites_in(at, size) if tag == 'ROFS']
        return end

    def shared(ref):
        kind = s.typed.get(ref)
        return kind and t.typed.get(ref) == kind and s.data[ref + 8:ref + s.size(ref)] == t.data[ref + 8:ref + s.size(ref)]

    added = []
    for name, off in named:
        if name in have:
            continue
        size = end_of(off) - off
        t.append(bytes(off % 16), 16)           # its command data stays 16-byte aligned
        new = t.append(bytes(s.data[off:off + size]), 1)
        for at in [o for o in s.starts if off <= o < off + size]:
            t.set_u64(new + at - off, (s.u64(at) & ~0xFFFFFFFF) | t.types.index(s.typed[at]))
            t.add_site('RVTB', new + at - off)
        for tag, at in list(s.sites_in(off, size)):
            to = new + at - off
            if tag == 'RSTT':
                t.set_u64(to, t.string_index(s.strings[s.u64(at)]))
            elif tag == 'ROFS' and off <= s.ref(at) < off + size:
                t.set_u64(to, (s.u64(at) & ~rr.MASK) | new + s.ref(at) - off)
            elif tag == 'ROFS' and shared(s.ref(at)):
                pass
            elif tag == 'RHND' and s.u32(at) & rr.NAMED:
                thing, space = s.handle(s.u32(at))
                t.set_u32(to, t.handle_of(thing, space, True))
                spaces = s.depends[0::2]
                if space in spaces and space not in t.depends[0::2]:
                    t.depends += [space, s.depends[2 * spaces.index(space) + 1]]
            else:
                raise ValueError(f'{name}: unexpected {tag} reference')
            t.add_site(tag, to)
        added.append((name, new))
    root, names, _ = t.roots()
    t.grow(root, [o for _, o in added])
    t.grow(names, [n for n, _ in added], 16)
    log(f'icons: {", ".join(n for n, _ in added)} added')
    return t.build()


def check(path, data):
    """raises when a reference of an igz leads nowhere: the game would crash loading it, or only sometimes"""
    f = File(data)
    size, plain, named = len(f.data), sum(not e[1] & rr.NAMED for e in f.named), sum(bool(e[1] & rr.NAMED) for e in f.named)
    externals = next((b[1] for b in f.fixups if b[0] == 'EXID'), None)

    def fail(tag, site, why):
        raise ValueError(f'{path}: {tag} at {site:#x}: {why}')

    for site in f.sites.get('RSTT', []):
        if f.u64(site) >= len(f.strings):
            fail('RSTT', site, 'no such string')
    for site in f.sites.get('ROFS', []):
        if f.ref(site) >= size:
            fail('ROFS', site, 'outside the file')
    for site in f.sites.get('RPID', []):
        if not f.u64(site + 8) and f.u32(site):
            fail('RPID', site, 'an empty memory reference with a size')
    for site in f.sites.get('RHND', []):
        value = f.u32(site)
        if value & 0x7FFFFFFF >= (named if value & rr.NAMED else plain if externals is None else externals):
            fail('RHND', site, 'no such handle')
    for site in f.sites.get('RNEX', []):
        if f.u64(site) & 0x7FFFFFFF >= plain:        # with or without its high bit
            fail('RNEX', site, 'no such name')


class Package:
    def __init__(self, path):
        self.zip = zipfile.ZipFile(path)
        name = next(n for n in self.zip.namelist() if n == 'mod.json' or n.endswith('/mod.json'))
        self.prefix = name[:-len('mod.json')]
        self.manifest = json.loads(self.zip.read(name))

    def read(self, payload):
        return self.zip.read(self.prefix + payload)

    def registration(self):
        """(operation, entries) of its update archive holding a registration"""
        for op in self.manifest['operations']:
            if op['kind'] == 'game_file' and rr.update_number(op['target']) is not None:
                with tempfile.NamedTemporaryFile(suffix='.pak', delete=False) as t:
                    with self.zip.open(self.prefix + op['payload']) as src:
                        while block := src.read(1 << 20):
                            t.write(block)
                entries = rr.read_archive(t.name)
                if rr.registration(entries):
                    return op, entries, Path(t.name)
                Path(t.name).unlink()
        raise ValueError(f'{self.manifest["id"]}: no racer registration')


def game_entries(game):
    """{logical path: (archive name, index, bytes)}: the newest copy of each entry of update.pak, update2.pak"""
    out = {}
    for name in ('update.pak', 'update2.pak'):
        archive = Archive(Path(game) / 'archives' / name)
        try:
            for i in range(len(archive.names)):
                out[archive.logical(i)] = (name, i, archive.read(i))
        finally:
            archive.f.close()
    return out


def title_of(game):
    sfo = (Path(game) / 'sce_sys/param.sfo').read_bytes()
    found = re.search(rb'CUSA\d{5}', sfo)
    if not found or found.group().decode() not in EDITIONS:
        raise ValueError('not a supported edition')
    return found.group().decode()


def first_season(game, languages):
    """update.pak's copies of the Grand Prix menus (tools/gp_menu.py)"""
    wanted = gp_menu.first_season_paths(languages)
    archive = Archive(Path(game) / 'archives' / 'update.pak')
    try:
        return {archive.logical(i).lower(): archive.read(i) for i in range(len(archive.names))
                if archive.logical(i).lower() in wanted}
    finally:
        archive.f.close()


def build(base_zip, racer_zips, game, ident, version, out, log=print, season=None, gp_video=None, override=None,
          skin_art=None, miku_song=None):
    title = title_of(game)
    languages = EDITIONS[title]
    base = Package(base_zip)
    racers = [Package(p) for p in racer_zips]
    base_op, reg, template = base.registration()
    own = game_entries(game)
    base_system = reg[rr.SYSTEM]
    for racer in racers:
        op, entries, path = racer.registration()
        path.unlink()
        new = [d for d in rr.driver_names(entries[rr.SYSTEM]) if d not in rr.driver_names(reg[rr.SYSTEM])]
        for driver in new:
            rr.add_racer(reg, entries, driver)
        for p, d in entries.items():
            if p not in (rr.SYSTEM, rr.LISTING) and not rr.LANGUAGE.match(p):
                reg.setdefault(p, d)
        log(f'{racer.manifest["id"]}: {", ".join(new)} added')
    reg[rr.SYSTEM] = drop_outfits(reg[rr.SYSTEM], DROPPED_OUTFITS, log)
    # A racer's icons file would hide the base's edit of the same one (its update archive is loaded later): both.
    edits = {op['asset'].lower(): op for op in base.manifest['operations'] if op['kind'] == 'archive_asset'}
    icons = next(p for p in reg if p.lower() == ICONS) if any(p.lower() == ICONS for p in reg) else None
    if icons and ICONS in edits:
        reg[icons] = add_materials(base.read(edits[ICONS]['payload']), reg[icons], log)
    # the edition's languages
    for lang in languages:
        path = LNG.format(lang)
        if path in reg:
            continue
        source = LNG.format('mx') if lang == 'es' and LNG.format('mx') in reg else LNG.format('en')
        reg[path], count = add_texts(own[path][2], reg[source])
        log(f'{path}: the game\'s with {count} texts from {source}')
    for p in [p for p in reg if rr.LANGUAGE.match(p) and p.split('_')[-1][:-4] not in languages]:
        del reg[p]
    season_assets = {}
    if season:
        # the Grand Prix season (tools/gp_season.py): the new items locked, won in the Grand Prix or sold
        season = gp_season.load(season)
        reg[rr.SYSTEM] = gp_season.lock(reg[rr.SYSTEM], season, log)
        lower = {p.lower(): p for p in own}
        market, ids, products, skus = gp_season.marketplace(own[lower[gp_season.MARKETPLACE.lower()]][2], season, log)
        season_assets = {
            lower[gp_season.MARKETPLACE.lower()]: market,
            lower[gp_season.ACHIEVEMENTS.lower()]:
                gp_season.achievements(own[lower[gp_season.ACHIEVEMENTS.lower()]][2], products, log),
            lower[gp_season.GP_CONFIG.lower()]:
                gp_season.gp_config(own[lower[gp_season.GP_CONFIG.lower()]][2], season, log),
        }
        log(f'server slots: {json.dumps(gp_season.server_slots(season, ids))}')
        log(f'server champion: {ids[season["champion"]]}')
        log(f'server nitro bonus: {json.dumps(gp_season.server_nitro_bonus(reg[rr.SYSTEM], season, ids))}')
        log(f'server skus: {json.dumps({k: {"items": [i], "full_price": p, "name": pit_stop.picture(n) + "_sku"} for k, (n, p, i) in skus.items()})}')
        for p, d in pit_stop.files(own, reg, season, log).items():
            if p in reg:
                raise ValueError(f'{p}: in the registration too')
            reg[p] = d
        for p, d in gp_menu.entries(own, first_season(game, languages), languages, season, log).items():
            if p in reg:
                raise ValueError(f'{p}: in the registration too')
            reg[p] = d
    mask_assets = {}
    if miku_song:
        # Miku's own mask (tools/miku_mask.py): a faction of her own, Aku Aku with her music
        reg[rr.SYSTEM] = miku_mask.faction(reg[rr.SYSTEM], log)
        own.update(miku_mask.hub_entry(game))
        mask_assets, samples = miku_mask.entries(own, miku_mask.song_samples(own, miku_song, log), game, add_materials, log)
        reg.update(samples)
    # more country flags, after the game's stickers (tools/extra_flags.py)
    flag_assets = {extra_flags.PACKAGE: extra_flags.apply({p: e[2] for p, e in own.items()}, reg, add_materials, log=log)}
    if skin_art:
        skin_portraits.apply(reg, skin_art, log)     # the new skins' portraits (tools/skin_portraits.py)
    made = [p for p, d in reg.items() if d[:4] == b'ZGI' and own.get(p, (0, 0, b''))[2] != d]
    for p in made:
        try:
            check(p, reg[p])
        except ValueError as error:
            if 'expected a fixup section' not in str(error):     # a texture or a model: several data sections
                raise
    log(f'{len(made)} files checked')
    with tempfile.TemporaryDirectory() as tmp:
        update = Path(tmp) / 'update.pak'
        template_archive = Archive(template)
        template_archive.f.close()
        rr.write(update, reg, template_archive)
        template.unlink()
        update_data = update.read_bytes()
    payloads = {}

    def payload(data):
        h = sha(data)
        payloads['assets/' + h] = data
        return 'assets/' + h, h

    edition = Package(override) if override else None
    newer = {op['target'].lower(): op for op in edition.manifest['operations'] if op['kind'] == 'game_file'} if edition else {}
    operations = []
    for pkg in [base, *racers]:
        for op in pkg.manifest['operations']:
            if op['kind'] == 'game_file':
                if rr.update_number(op['target']) is not None or dropped_archive(op['target'], DROPPED_OUTFITS):
                    continue
                data = pkg.read(op['payload'])
                mine = newer.get(op['target'].lower())
                if mine and mine['patched_sha256'] != sha(data):
                    data = edition.read(mine['payload'])
                    log(f'{op["target"]}: {edition.manifest["id"]} {edition.manifest["version"]}')
                if pkg is not base and re.fullmatch(r'archives/driver[a-z0-9]+\.pak', op['target'], re.I):
                    data = racer_voices.localize(data, title, log, op['target'])
                p, h = payload(data)
                operations.append({**op, 'payload': p, 'patched_sha256': h})
            elif op['kind'] == 'archive_asset' and pkg is base:
                asset = op['asset']
                if asset in (rr.SYSTEM, extra_flags.ICONS):
                    data = reg[asset]              # the registration's, now with the racers and the flags
                elif rr.LANGUAGE.match(asset):
                    continue                        # texts: every language of the edition below
                else:
                    data = base.read(op['payload'])
                archive, index, original = own[asset]
                if archive != op['archive']:
                    raise ValueError(f'{asset}: in {archive} in this edition')
                p, h = payload(data)
                operations.append({'kind': 'archive_asset', 'archive': archive, 'asset': asset, 'index': index,
                                   'original_sha256': sha(original), 'payload': p, 'patched_sha256': h})
            else:
                raise ValueError(f'{pkg.manifest["id"]}: operation {op["kind"]} not supported here')
    # The texts are only in the registration (its update archive, loaded last, holds every language's whole file):
    # the game's own .lng entries stay the game's, so players' localized_strings over them still apply
    # (scripts/mod_overlays.py: later_texts puts them in the registration's copy too).
    if gp_video:
        # the Grand Prix's video, a new file (Bink; the game plays a Bink 1 file under a .bk2 name)
        target = f'archives/{gp_menu.VIDEO}.bk2'
        data = Path(gp_video).read_bytes()
        p, h = payload(data)
        operations.append({'kind': 'game_file', 'target': target, 'original_sha256': None, 'payload': p,
                           'patched_sha256': h})
        log(f'{target}: {Path(gp_video).name}, {len(data)} bytes')
    for asset, data in [*season_assets.items(), *mask_assets.items(), *flag_assets.items()]:
        archive, index, original = own[asset]
        p, h = payload(data)
        operations.append({'kind': 'archive_asset', 'archive': archive, 'asset': asset, 'index': index,
                           'original_sha256': sha(original), 'payload': p, 'patched_sha256': h})
    p, h = payload(update_data)
    operations.append({'kind': 'game_file', 'target': base_op['target'], 'original_sha256': None, 'payload': p,
                       'patched_sha256': h})
    game_texts_kept(operations)
    authors = ', '.join(dict.fromkeys(pkg.manifest['author'] for pkg in [base, *racers]))
    manifest = {
        'schemaVersion': 2, 'id': ident, 'name': 'OCTR content', 'version': version, 'author': authors,
        'description': '\n\n'.join(f'{pkg.manifest["name"]} {pkg.manifest["version"]} ({pkg.manifest["author"]}): '
                                   f'{pkg.manifest["description"]}' for pkg in [base, *racers]),
        'requiresCapabilities': sorted({c for pkg in [base, *racers] for c in pkg.manifest['requiresCapabilities']}),
        'compatibility': {'online': 'allowed'},
        'files': [{'file': 'octr-mod.required', 'sha256': sha(REQUIRED), 'bytes': len(REQUIRED)}] +
                 [{'file': name, 'sha256': name[7:], 'bytes': len(data)} for name, data in sorted(payloads.items())],
        'operations': operations,
    }
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        z.writestr('octr-mod.required', REQUIRED)
        z.writestr('mod.json', json.dumps(manifest, indent=1, ensure_ascii=False))
        for name, data in sorted(payloads.items()):
            z.writestr(name, data)
    log(f'{out.name}: {title}, {len(operations)} operations, {out.stat().st_size} bytes, sha256 {sha(out.read_bytes())}')
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--base', required=True)
    p.add_argument('--racer', action='append', default=[])
    p.add_argument('--game', required=True)
    p.add_argument('--id', required=True)
    p.add_argument('--version', required=True)
    p.add_argument('--out', required=True)
    p.add_argument('--gp-season', help='a Grand Prix season (tools/gp_season.json)')
    p.add_argument('--gp-video', help="the Grand Prix's CTR TV video (a Bink file)")
    p.add_argument('--override', help="a package of this edition whose game files replace the base's")
    p.add_argument('--miku-mask', help="a song: Miku's mask is Aku Aku with this music (tools/miku_mask.py)")
    p.add_argument('--skin-art', help="the new skins' portrait pictures (tools/skin_art, tools/skin_portraits.py)")
    a = p.parse_args()
    build(a.base, a.racer, a.game, a.id, a.version, a.out, season=a.gp_season, gp_video=a.gp_video, override=a.override,
          skin_art=a.skin_art, miku_song=a.miku_mask)


if __name__ == '__main__':
    main()
