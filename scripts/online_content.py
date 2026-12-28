#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""What a launch plays online with, for public matchmaking and Ranked (private rooms take anything):

  clean       the game's own files and the port's own patches
  characters  plus mods that only add racers, outfits and skins (checked file by file)
  modified    anything else: the player's own executable patches, mods that change items, tracks,
              karts, physics or game rules, or a character mod that carries such a change

The game sends the class to RyuNET (BB_ONLINE_CONTENT, src/runtime_http.c X-RyuNET-Content) and refuses
public matchmaking and Ranked itself when it is "modified" (src/runtime_public_itemless.c).

How a character mod is told apart (checked 2026-11-18 on eight GameBanana racers: CJ, Donald, Luigi,
Mario, Miku, Shrek, Sonic, SpongeBob):
  - its archives' entries are new files, or byte-identical copies of the game's, or visual files
    (textures, materials, models, outfits, animations, sounds, effects) even when they replace the
    game's; a game script (vsc/) only when identical or in VISUAL_SCRIPTS;
  - its looseData/systemData.igz (every racer mod carries a whole one) only ADDS objects of
    ADDED_TYPES; every other object is the game's own, compared by content and by what its
    references point at, never by position (CONTAINERS, which list the new objects, may grow).
    Driver stats, kart physics, boosts, item odds, AI difficulty live in other types, so a mod that
    changes them is "modified" (tested: boost power, global kart data, max speed, AI difficulty);
  - texts (.lng) and the character listing only name and list racers.
A modified game can still claim anything: this keeps out mods and patches, not a rebuilt client.

Usage (run.py and run.sh, after scripts/patches.py; prints class=<...> then the reasons):
  online_content.py --game <the game folder> --view <the launch's game view> --out <out>
      [--file-map <BB_MOD_FILE_MAP>] [--archive-plan <BB_MOD_ARCHIVE_PLAN>] [--layout-dir <dir>]
"""
import argparse
import hashlib
import json
import lzma
import os
import struct
import xml.etree.ElementTree as ET
import zlib
from pathlib import Path

from archive_reader import Archive
import archive_patch

CLEAN, CHARACTERS, MODIFIED = 'clean', 'characters', 'modified'

ADDED_TYPES = {'CRacerDriverData', 'CDriverSkinData', 'CDriverSkinDataList', 'COutfitData',
               'COutfitMaterialPackage', 'COutfitMaterialPackageList'}
CONTAINERS = {'CRacerDriverDataList', 'CSystemData', 'igNameList', 'igObjectList'}
SYSTEM_DATA = 'loosedata/systemdata.igz'
# Folders of visual files: a character mod may replace the game's own there too (Miku replaces the
# trophy girls' textures, Mario and Luigi the shared hurt effects and the small drivers' animations).
VISUAL = ('textures/', 'materialinstances/', 'actors/', 'actors_stripped/', 'outfits/', 'characters/',
          'packages/generated', 'anims/', 'behaviors/drivers/', 'behavior_events/drivers/',
          'sound_samples/', 'sound_streams/', 'sounds/', 'vfx/', 'models/', 'fonts/',   # sound: custom music too
          'ui/')        # HUDs: the screens' layouts and pictures (their scripts, vsc/ui/, only when approved)
# Game scripts that character mods change and that only draw effects (read: what a hit looks like)
VISUAL_SCRIPTS = {'vsc/common/common_driver_victimfx.igz'}
TEXTS = ('loosedata/systemdata_',)          # .lng: names of the new racers
LISTINGS = {'characterlisting.igz'}


def sha(data):
    return hashlib.sha256(data).hexdigest()


# ---- the port's own executable patches ----
# Patches of the package's patches/ folder that public play allows, by content: the player's own XML
# files live in the same folder on Windows, and a bundled file can be edited. Generated from the
# repository's patches/*.xml by patch_digests() (a name per game version: EU has two);
# tests/test_online_content.py keeps it current.
TRUSTED_PATCHES = {
    'CrashTeamRacing.xml/60 FPS Unlock': {'73cc120f4199'},
    'CrashTeamRacing.xml/Disable Motion Blur': {'1afd4b7cfd53'},
    'CrashTeamRacing.xml/Resolution Patch (1080p for PS4 Pro)': {'929be3d2d320'},
    'CrashTeamRacingEU.xml/60 FPS Unlock': {'bdc816858a4f', 'e1c58d7d0673'},
    'CrashTeamRacingEU.xml/Disable Motion Blur': {'1afd4b7cfd53', 'e2fda5c1a8f5'},
    'CrashTeamRacingEU.xml/Resolution Patch (1080p for PS4 Pro)': {'6cfa8a868b22', '70b234720583'},
    'CrashTeamRacingOnline.xml/Online: custom Demonware key': {'82b3ba109feb'},
    'CrashTeamRacingOnlineEU.xml/Online: custom Demonware key': {'e94f7ec0be7a'},
    'CrashTeamRacingUnlockAll.xml/Unlock Everything': {'279c0871903f'},
    'CrashTeamRacingUnlockAllEU.xml/Unlock Everything': {'8fdf660bca15'},
}


# Mods' executable patches reviewed and allowed in public play, by content: the exact code reviewed,
# whatever the file or the patch is called (a changed byte is another digest, "modified").
APPROVED_MOD_PATCHES = {
    '54f024bf4952': 'Input Display 1.0.1 (Onur): draws the pressed buttons, USA 1.21',
    # the same code for EU 1.21 (tools/port_patch_eu.py; its one call into the game moves 0x149fca0 -> 0x149fc90)
    'dc2025aa9102': 'Input Display 1.0.1 (Onur): draws the pressed buttons, EU 1.21',
    # the port's own packages by calum (scripts/tacho_cnk.py), on for everyone
    'b4ba934b5977': 'CNK Sounds: countdown and final lap sounds of the Nitro Kart tracks, USA 1.21',
    'ec055f53aa7e': 'CNK Sounds, EU 1.21',
    'cb3a531fc42b': 'Customisation Loadouts: saved racer, skin and kart sets, USA 1.21',
    'b29578a6a415': 'Customisation Loadouts, EU 1.21',
}
# Those packages' mod.json by SHA-256, which names the SHA-256 of each of their files: sounds, the Nitro Kart tracks'
# zones in the track menu (the online vote goes by track name) and the customization screen's layout.
OWN_MANIFESTS = {
    '11ede93b261617263ee70a486e4546ffaa5f5c803a0a0c4fc4ecc7140aea68fe',     # cnk-restored-tacho.zip
    'f53bb553d19f7c47c852503cf43222e1b82c375e04386c8ad495f3bd131e9b0e',     # cnk-restored-tacho-eu.zip
    'cb329853e12710a601ad2a06e1ae4a7ff146c59ed162484458c7c403eff9da7d',     # the same two, their sounds at the game's level
    '3d92bb1c0e8c23fab362d36faba020146759e1c3a7701f8cfe7f0e62caee88a1',     # (the packages carry these)
    '70091b32546fbacd56f3eb59812a96a672108f1b8dd62a145973b1b2871d9d5a',     # loadouts-tacho.zip
    '127d566500b55d5ee5717da85e95f27e6b6644d5bb3a7f40eddc57ee5c3273ac',     # loadouts-tacho-eu.zip
}


# The port's official new tracks (scripts/track_content.py): the files their packages put in the game
# folder (scripts/mods.py), allowed in public play and Ranked by content: the exact release of the track
# (a changed byte is another digest, "modified"). Their lists and texts are made by the port in out/.
APPROVED_TRACK_FILES = {
    # Neo Bowser City 1.3.1 (PanchoPewPew)
    'archives/t929_neo_bowser_city.pak': '63176e1e3fe8553003693cd9b21d3f896bc3963de345a30038d3d66024d7e444',
    'archives/octane_ui_race_select_neo_bowser_city.bk2':
        'c8a126e96573c01489508600b40aa2319765e277be40750e5c577eed25f0f22f',
}


def approved_track_file(relative, path):
    # Since 1.3.2 (27/11) the official tracks' files ship encrypted (tools/content_crypt.py): only the port's
    # key makes one, so an encrypted file is the port's own content (a fake one is garbage to the game).
    if archive_patch.encrypted(path):
        return True
    want = APPROVED_TRACK_FILES.get(relative.lower())
    if not want:
        return False
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest() == want


# The patches scripts/patches.py writes itself (render_plan_patches, theme_patches, end_race_patches,
# gp_end_patches)
PORT_PATCHES = ('render/', 'theme/', 'end_race/', 'gp_end/', 'nitro_bar/', 'lap_event/',
                'mask/')


def patch_digest(meta, value=True):
    """The content of one <Metadata> patch: its lines' writes, not its name or formatting (value=False:
    where it writes, not what: the online key patch's shape)"""
    keys = ('Type', 'Address', 'Value', 'Signature', 'SignatureOffset', 'ExpectedSHA256')
    lines = []
    for line in meta.iter('Line'):
        lines.append('|'.join(str(line.get(k, '')).strip().lower() if value or k != 'Value' else ''
                              for k in keys))
    return sha('\n'.join(lines).encode())[:12]


# scripts/online_key_local.py rewrites the online key patch with another server's public key (a local
# or private RyuNET): the same single write, another key. By its shape (patch_digest value=False).
ONLINE_KEY_PATCHES = {
    'CrashTeamRacingOnline.xml/Online: custom Demonware key': '6887a6f03ec0',
    'CrashTeamRacingOnlineEU.xml/Online: custom Demonware key': 'e6ff92e1caf2',
}


def patch_digests(folder):
    """{key: digest} of every patch of folder/*.xml (all versions: the key is file/name per AppVer)"""
    out = {}
    for path in sorted(Path(folder).glob('*.xml')):
        try:
            root = ET.parse(path).getroot()
        except ET.ParseError:
            continue
        for meta in root.iter('Metadata'):
            out.setdefault(f'{path.name}/{meta.get("Name")}', set()).add(patch_digest(meta))
    return out


def patch_reasons(applied, patch_dirs, layout_dir, app_version, title_id):
    """Reasons the applied patches (out/patches-applied.json keys) are not the port's own"""
    import patches
    # the patch each key was applied from: this game version's, the later folder's (as patches.py)
    used = {key: meta for key, _, meta in patches.all_external_patches(patch_dirs, app_version, title_id)}
    generated = set(patch_digests(layout_dir)) if layout_dir else set()
    reasons = []
    for key in applied:
        # made by the port itself (patches.py: the internal resolution or DLSS render plan, the title
        # theme, the online race end; the aspect ratio's layout) or Pack Tacho (verified)
        if key.startswith(PORT_PATCHES) or key in generated or patches.tacho_pack_patch(key):
            continue
        meta = used.get(key)
        if meta is not None and not any(True for _ in meta.iter('Line')):
            continue        # writes nothing: the mod library's switch of a package (OCTR-Mod-Library.xml)
        if meta is not None and (patch_digest(meta) in TRUSTED_PATCHES.get(key, set()) or
                                 patch_digest(meta) in APPROVED_MOD_PATCHES or
                                 patch_digest(meta, value=False) == ONLINE_KEY_PATCHES.get(key)):
            continue
        reasons.append(f'executable patch "{key}"')
    return reasons


# ---- the game's files ----
class GameIndex:
    """Where each entry path of the game's archives is, read lazily: its copies' digests."""

    def __init__(self, game):
        self.archives = {}
        self.where = {}
        folder = Path(game) / 'archives'
        for path in sorted(folder.glob('*.pak')) if folder.is_dir() else []:
            try:
                archive = Archive(path)
            except ValueError:
                continue
            self.archives[path.name.lower()] = archive
            for f in archive.files:
                self.where.setdefault(f['path'].lower(), []).append((archive, f))
        self._digests = {}
        self.own = {}               # the port's own content (scripts/builtin_content.py): path -> digests
        self.own_system = None      # its systemData.igz, which the racers of mods are added to

    def add_own(self, path, data):
        """An entry of the port's own content: counted as the game's"""
        key = path.lower().replace('\\', '/')
        self.own.setdefault(key, set()).add(sha(data))
        if key == SYSTEM_DATA:
            self.own_system = data

    def has(self, path):
        return path.lower() in self.where or path.lower() in self.own

    def digests(self, path):
        key = path.lower()
        if key not in self._digests:
            self._digests[key] = {sha(a.extract(f)) for a, f in self.where.get(key, [])}
        return self._digests[key] | self.own.get(key, set())

    def system_data(self):
        """The game's own systemData.igz: the last update archive's (update2 in 1.21); with the port's own
        content, its copy (the game's racers and karts, with that content's outfits and cosmetics)"""
        if self.own_system is not None:
            return self.own_system
        for name in sorted(self.archives, reverse=True):
            if name.startswith('update'):
                for f in self.archives[name].files:
                    if f['path'].lower() == SYSTEM_DATA:
                        return self.archives[name].extract(f)
        for archive, f in self.where.get(SYSTEM_DATA, []):
            return archive.extract(f)
        return None


# ---- systemData: only racers, outfits and skins added ----
class _Canon:
    """Objects of an IGZ with their content: bytes, strings by text, references by what they point at
    (the target's type and its own content, two levels deep), memory blocks by their content."""

    def __init__(self, blob):
        from bisect import bisect_right
        from igz_file import Igz
        self._bisect = bisect_right
        self.igz = g = Igz(blob)
        self.objs = g.objects()
        self.size_of = {t: g.sizes[i] for i, t in enumerate(g.types)}
        self.refs = set(g.sites.get('ROFS', []))
        self.strs = set(g.sites.get('RSTT', []))
        self.mems = set(g.sites.get('RPID', []))
        self.type_at = dict(self.objs)
        bounds = {o for o, _ in self.objs}
        bounds.update(g.u64(s) & 0x7fffffffffffffff for s in self.mems)
        self.bounds = sorted(bounds) + [len(g.data)]
        self.memo = {}

    def _block(self, start):
        i = self._bisect(self.bounds, start)
        return start, self.bounds[i] if i < len(self.bounds) else len(self.igz.data)

    def _flat(self, start, end, depth):
        g, out, o = self.igz, [], start
        while o < end:
            if o in self.strs:
                i = g.u64(o)
                out.append(b'S' + (g.strings[i].encode() if i < len(g.strings) else b'?'))
                o += 8
            elif o in self.refs:
                t = self.type_at.get(g.u64(o))
                out.append(b'R?' if t is None else b'R' + t.encode() + (self.sig(g.u64(o), depth - 1) if depth > 0 else b''))
                o += 8
            elif o in self.mems:
                t = g.u64(o) & 0x7fffffffffffffff
                if t == 0:
                    out.append(b'M0')           # a null block (an empty table)
                elif depth > 0:
                    out.append(b'M' + hashlib.sha1(self._flat(*self._block(t), depth - 1)).digest())
                else:
                    out.append(b'M')
                o += 8
            else:
                out.append(bytes(g.data[o:o + 4]))
                o += 4
        return b''.join(out)

    def sig(self, off, depth=2):
        key = (off, depth)
        if key not in self.memo:
            self.memo[key] = b''                # a reference cycle reads as empty
            self.memo[key] = hashlib.sha1(self._flat(off, off + self.size_of[self.type_at[off]], depth)).digest()
        return self.memo[key]

    def by_type(self):
        from collections import Counter, defaultdict
        out = defaultdict(Counter)
        for off, t in self.objs:
            out[t][self.sig(off)] += 1
        return out


def system_data_reasons(mod_blob, game_blob):
    """Why a mod's systemData.igz is more than new racers, outfits and skins ([] when it is not)"""
    if game_blob is None:
        return ['its systemData has no game copy to compare with']
    try:
        game, mod = _Canon(game_blob).by_type(), _Canon(mod_blob).by_type()
    except (ValueError, KeyError, IndexError, struct.error) as error:
        return [f'its systemData cannot be read ({error})']
    changed = []
    for t in sorted(set(game) | set(mod)):
        if t in CONTAINERS:
            continue
        if game[t] - mod[t] or (mod[t] - game[t] and t not in ADDED_TYPES):
            changed.append(t)
    return [f'its systemData changes {", ".join(changed[:6])}{"..." if len(changed) > 6 else ""}'] if changed else []


# ---- one entry, one archive ----
PAK_MAGIC = 0x1a414749


def bytes_archive(data):
    """An archive read from bytes (a .pak that is itself an entry of another), None when it is not one."""
    if len(data) < 56 or struct.unpack_from('<I', data, 0)[0] != PAK_MAGIC:
        return None
    archive = object.__new__(Archive)
    archive.path = Path('entry.pak')
    archive.data = data
    archive._index(data, lambda o: struct.unpack_from('<I', data, o)[0])
    return archive


def nested_pak_reasons(path, data, game, depth):
    """A character's archives (archives/DriverX*.pak) live inside update.pak: a mod package replaces such
    an entry whole (25/11: Hatsune Megumi, the Motorsport skins). Checked entry by entry like a loose mod
    archive; an entry identical to the one of the game's own copy of that archive is the game's."""
    try:
        mod = bytes_archive(data)
    except (ValueError, struct.error, UnicodeDecodeError) as error:
        return [f'{path} cannot be read ({error})']
    if mod is None:
        return [f'it changes {path}' if game.has(path.lower()) else f'it adds {path}']
    own = {}
    for archive, f in getattr(game, 'where', {}).get(path.lower().replace('\\', '/'), []):
        try:
            copy = bytes_archive(archive.extract(f))
        except (ValueError, struct.error, UnicodeDecodeError):
            continue
        for entry in copy.files if copy else []:
            own.setdefault(entry['path'].lower(), set()).add(sha(copy.extract(entry)))
    out = []
    for entry in mod.files:
        blob = mod.extract(entry)
        if sha(blob) in own.get(entry['path'].lower(), ()):
            continue
        out += [f'{path}: {r}' for r in entry_reasons(entry['path'], blob, game, depth + 1)]
        if len(out) >= 4:
            break
    return out


def entry_reasons(path, data, game, depth=0):
    """Why one file a mod gives the game is not a character mod's ([] when it is)"""
    key = path.lower().replace('\\', '/')
    if game.has(key) and sha(data) in game.digests(key):
        return []                               # the game's own file, copied along
    if key.endswith('.pak') and depth < 2:
        return nested_pak_reasons(path, data, game, depth)
    if key == SYSTEM_DATA:
        return system_data_reasons(data, game.system_data())
    if key in LISTINGS or (key.startswith(TEXTS) and key.endswith('.lng')):
        return []
    if key.startswith('vsc/'):
        return [] if key in VISUAL_SCRIPTS else [f'it changes the game script {path}']
    if key.startswith(VISUAL):
        return []
    return [f'it changes {path}' if game.has(key) else f'it adds {path}']


def archive_reasons(path, game, label):
    # The port's own encrypted content (tools/content_crypt.py; the official tracks since 1.3.2, 27/11): only
    # the port's key makes one, and its data cannot be read here (read as a plain archive it failed: LZMAError,
    # "Online content: could not be checked", 28/11). Anything else made to look like one is garbage to the game.
    if archive_patch.encrypted(path):
        return []
    try:
        archive = Archive(path)
    except (ValueError, OSError) as error:
        return [f'{label}: cannot be read ({error})']
    out = []
    for f in archive.files:
        try:
            data = archive.extract(f)
        except (ValueError, OSError, AssertionError, IndexError, lzma.LZMAError, zlib.error) as error:
            return out + [f'{label}: cannot be read ({type(error).__name__} in {f["path"]})']
        for reason in entry_reasons(f['path'], data, game):
            out.append(f'{label}: {reason}')
            if len(out) >= 4:
                return out
    return out


def read_file_map(path):
    """[(guest relative path, source file)] of a BBFILE01 map (scripts/mod_overlays.py file_map)"""
    data = Path(path).read_bytes()
    if data[:8] != b'BBFILE01':
        raise ValueError('not a mod file map')
    count, = struct.unpack_from('<I', data, 8)
    out, p = [], 12
    for _ in range(count):
        a, b = struct.unpack_from('<II', data, p)
        p += 8
        out.append((data[p:p + a].decode(), data[p + a:p + a + b].decode()))
        p += a + b
    return out


def inside(path, folder):
    """Whether a file is in a folder. A folder deep in the disk is written in Windows' extended form (\\\\?\\C:\\...) in some
    places and in the usual one in others: the launcher's own menus passed for a mod's in one (19/12)."""
    from mod_components import plain_path
    return plain_path(Path(path).resolve()).is_relative_to(plain_path(Path(folder).resolve()))


def own_package(path):
    """The folder of the port's own content package (scripts/builtin_content.py) a file of a launch comes from,
    None for any other: the launcher unpacks a package into mod-state/packages/<its SHA-256>/<id>/, and that
    package is pinned by its SHA-256 (scripts/components.py), so its files are the release's (a changed one is
    another package). Or of one of OWN_MANIFESTS' packages, its files checked."""
    try:
        import builtin_content
        pinned = builtin_content.digests()
    except ImportError:
        pinned = set()
    parts = Path(path).parts
    for i, part in enumerate(parts[:-1]):
        if part.lower() in pinned:
            return Path(*parts[:i + 2])
    for folder in (Path(path), *Path(path).parents):
        if (folder / 'mod.json').is_file():
            return folder if own_manifest(folder) else None
    return None


_manifests = {}


def own_manifest(folder):
    """whether the package unpacked in folder is one of OWN_MANIFESTS', every file as released"""
    if folder not in _manifests:
        try:
            manifest = (folder / 'mod.json').read_bytes()
            _manifests[folder] = sha(manifest) in OWN_MANIFESTS and all(
                sha((folder / f['file']).read_bytes()) == f['sha256'] for f in json.loads(manifest)['files'])
        except (OSError, ValueError, KeyError):
            _manifests[folder] = False
    return _manifests[folder]


def own_content(game, file_map, archive_plan):
    """The launch's files from the port's own content, given to `game` as the game's own, all its archives' entries
    too (so a racer registration merged from it and a mod's is judged against it): (file map sources, plan
    folders) to leave out of the check"""
    from mod_components import payload_bytes
    sources, folders, roots = set(), set(), {}
    for relative, source in (read_file_map(file_map) if file_map else []):
        root = own_package(source)
        if root:
            sources.add(source)
            roots[str(root)] = root
    records = json.loads(Path(archive_plan).read_text(encoding='utf-8')) if archive_plan else []
    for record in records:
        root = own_package(record['folder'])
        if root:
            folders.add(str(Path(record['folder'])))
            roots[str(root)] = root
    for root in roots.values():
        try:
            manifest = json.loads((root / 'mod.json').read_text(encoding='utf-8'))
        except (OSError, ValueError):
            continue
        ops = manifest.get('operations', [])
        # the archive edits first: the update archive's registration is read after them in the game, so its
        # systemData is the one that counts
        for op in [o for o in ops if o.get('kind') == 'archive_asset']:
            archive = game.archives.get(str(op.get('archive', '')).lower())
            if archive is not None and 0 <= op.get('index', -1) < len(archive.files):
                try:
                    game.add_own(op['asset'], payload_bytes(op, root, archive.extract(archive.files[op['index']])))
                except (ValueError, OSError):
                    pass
        for op in [o for o in ops if o.get('kind') == 'game_file']:
            path = root / op['payload']
            target = op['target'].lower()
            if not (target.startswith('archives/') and target.endswith('.pak')):
                if path.is_file():
                    game.add_own(op['target'], path.read_bytes())
                continue
            try:
                archive = Archive(path)
                for f in archive.files:
                    game.add_own(f['path'], archive.extract(f))
            except (ValueError, OSError, AssertionError, IndexError, lzma.LZMAError, zlib.error):
                pass
    return sources, folders


def mod_reasons(game_dir, view_dir, file_map, archive_plan, own_dir=None):
    """Why the launch's mods are more than character mods; (reasons, number of mod files looked at).
    own_dir: the launch's out folder; files the port makes there itself (scripts/online_mode.py's
    menus, through the same file map as mods: out/online-mode/cup-files.map) are not mods."""
    # The archive reader follows the launch's mod file map (BB_MOD_FILE_MAP, scripts/mod_file_paths.py)
    # when one is in the environment, as run.sh exports it: here the game's own files are read.
    import mod_file_paths
    mod_file_paths.configure({})
    has_view = bool(view_dir) and Path(view_dir).resolve() != Path(game_dir).resolve()
    has_map = bool(file_map) and Path(file_map).is_file()
    has_plan = bool(archive_plan) and Path(archive_plan).is_file()
    if not (has_view or has_map or has_plan):
        return [], 0                            # no mod: the game's archives are not even opened
    game = GameIndex(game_dir)
    reasons, looked = [], 0
    own_sources, own_folders = own_content(game, file_map if has_map else None, archive_plan if has_plan else None)
    # loose mods (scripts/mods.py): the view's files that are not the game's own
    if view_dir and Path(view_dir).resolve() != Path(game_dir).resolve():
        view = Path(view_dir)
        for path in sorted(view.rglob('*')):
            if not path.is_file():
                continue
            relative = path.relative_to(view).as_posix()
            original = Path(game_dir) / relative
            try:
                if original.is_file() and os.path.samefile(path, original):
                    continue
            except OSError:
                pass
            if approved_track_file(relative, path):
                continue                        # an official new track, as released
            looked += 1
            if relative.lower().startswith('archives/') and relative.lower().endswith('.pak'):
                reasons += archive_reasons(path, game, f'mod archive {path.name}')
            elif original.is_file() and original.read_bytes() == path.read_bytes():
                continue
            else:
                reasons.append(f'a mod changes the game folder file {relative}')
    # mod packages (scripts/mod_content.py): whole files redirected, entries replaced in archives
    for relative, source in (read_file_map(file_map) if file_map and Path(file_map).is_file() else []):
        if own_dir and inside(source, own_dir):
            continue                            # made by the port itself
        if source in own_sources:
            continue                            # the port's own content, as released
        looked += 1
        if relative.lower().startswith('archives/') and relative.lower().endswith('.pak'):
            reasons += archive_reasons(source, game, f'mod archive {Path(relative).name}')
        elif not approved_track_file(relative, source):     # the official tracks' preview videos (a drive without links)
            reasons += [f'mod file {relative}: {r}' for r in entry_reasons(relative, Path(source).read_bytes(), game)]
    if archive_plan and Path(archive_plan).is_file():
        from mod_components import payload_bytes
        for record in json.loads(Path(archive_plan).read_text(encoding='utf-8')):
            op, folder = record['operation'], Path(record['folder'])
            if str(folder) in own_folders:
                continue                        # the port's own content, as released
            looked += 1
            kind = op.get('kind', '')
            if kind == 'localized_strings' or kind.startswith('shader_'):
                continue
            if kind != 'archive_asset':
                reasons.append(f'a mod package operation "{kind}"')
                continue
            archive = game.archives.get(str(op.get('archive', '')).lower())
            if archive is None or not 0 <= op.get('index', -1) < len(archive.files):
                reasons.append(f'a mod package entry of {op.get("archive")}')
                continue
            try:
                data = payload_bytes(op, folder, archive.extract(archive.files[op['index']]))
            except (ValueError, OSError) as error:
                reasons.append(f'a mod package entry {op.get("asset")} ({error})')
                continue
            reasons += [f'mod entry {op.get("asset")}: {r}' for r in entry_reasons(op['asset'], data, game)]
    return reasons, looked


def stamp(view, lists, sources=()):
    """What the result depends on: the launch's game view and the mods' files used in place (sources) by size and time;
    its lists and patches (lists: files and folders) by content, as each launch writes them again"""
    h = hashlib.sha256(Path(__file__).read_bytes())

    def stat(name, path):
        try:
            st = os.stat(path)
            h.update(f'{name}|{st.st_size}|{st.st_mtime_ns}\n'.encode())
        except OSError:
            h.update(f'{name}|-\n'.encode())

    view = Path(view) if view else None
    for f in sorted(x for x in view.rglob('*') if x.is_file()) if view and view.is_dir() else []:
        stat(f.relative_to(view).as_posix(), f)
    for p in lists:
        p = Path(p) if p else None
        if not p or not p.exists():
            h.update(b'-\n')
            continue
        for f in [p] if p.is_file() else sorted(x for x in p.rglob('*') if x.is_file()):
            h.update(f'{f.name if f == p else f.relative_to(p).as_posix()}|{sha(f.read_bytes())}\n'.encode())
    for f in sources:
        stat(f, f)
    return h.hexdigest()


def mod_sources(file_map, archive_plan, own_dir):
    """The files of mods a launch uses where they are (mod_reasons): the file map's and the archive plan's, but not
    those the port makes in its out folder"""
    found = set()
    for _relative, source in (read_file_map(file_map) if file_map and Path(file_map).is_file() else []):
        if not inside(source, own_dir):
            found.add(source)
    if archive_plan and Path(archive_plan).is_file():
        for record in json.loads(Path(archive_plan).read_text(encoding='utf-8')):
            if record['operation'].get('payload'):
                found.add(str(Path(record['folder']) / record['operation']['payload']))
    return sorted(found)


def classify(game_dir, view_dir, out, file_map=None, archive_plan=None, layout_dir=None, patch_dirs=(),
             app_version='01.21', title_id='CUSA13795'):
    """(class, reasons) of this launch; cached in out/online-content.json until its inputs change"""
    out = Path(out)
    applied_path = out / 'patches-applied.json'
    applied = json.loads(applied_path.read_text(encoding='utf-8')) if applied_path.is_file() else []
    key = stamp(view_dir, [file_map, archive_plan, applied_path, layout_dir, *patch_dirs],
                mod_sources(file_map, archive_plan, out)) + app_version + title_id
    cache = out / 'online-content.json'
    try:
        kept = json.loads(cache.read_text(encoding='utf-8'))
        if kept.get('stamp') == key:
            return kept['class'], kept['reasons']
    except (OSError, ValueError, KeyError):
        pass
    reasons = patch_reasons(applied, patch_dirs, layout_dir, app_version, title_id)
    mods, looked = mod_reasons(game_dir, view_dir, file_map, archive_plan, out)
    reasons += mods
    result = MODIFIED if reasons else CHARACTERS if looked else CLEAN
    try:
        cache.write_text(json.dumps({'stamp': key, 'class': result, 'reasons': reasons}), encoding='utf-8')
    except OSError:
        pass
    return result, reasons


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('--game', required=True)
    p.add_argument('--view')
    p.add_argument('--out', required=True)
    p.add_argument('--file-map')
    p.add_argument('--archive-plan')
    p.add_argument('--layout-dir')
    p.add_argument('--patches-dir', action='append', default=[])
    p.add_argument('--app-version', default='01.21')
    p.add_argument('--title-id', default='CUSA13795')
    a = p.parse_args()
    result, reasons = classify(a.game, a.view or a.game, a.out, a.file_map, a.archive_plan, a.layout_dir,
                               a.patches_dir, a.app_version, a.title_id)
    print(f'class={result}')
    for reason in reasons:
        print(reason)


if __name__ == '__main__':
    main()
