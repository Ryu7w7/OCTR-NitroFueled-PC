"""The port's new tracks (scripts/track_content.py): the pieces that need no game files."""
from paths import ROOT  # noqa: F401
import json
import shutil
import tempfile
import threading
import unittest
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import track_content as tc


def package(root, **changes):
    folder = Path(root) / 'tracks' / 'neo'
    (folder / 'archives').mkdir(parents=True)
    for name in ('t929_neo_bowser_city.pak', 'update3.pak'):
        (folder / 'archives' / name).write_bytes(b'x')
    m = {'id': 'neo_bowser_city', 'level': 'octane/t929_neo_bowser_city/t929_neo_bowser_city',
         'archives': ['archives/t929_neo_bowser_city.pak'], 'registration': 'archives/update3.pak',
         'files': [], 'name_source': 't114_sewer_speedway', 'names': {'en': 'Neo Bowser City'}}
    m.update(changes)
    (folder / 'track.json').write_text(json.dumps(m), encoding='utf-8')
    return folder


class NameTests(unittest.TestCase):
    def test_title_and_text_path(self):
        self.assertEqual(tc.title('t929_neo_bowser_city'), 'T929_Neo_Bowser_City')
        self.assertEqual(tc.lng_path('t929_neo_bowser_city', 'mx',
                                     'maps/Octane/T114_Sewer_Speedway/T114_Sewer_Speedway_zoneInfo_mx.lng'),
                         'maps/Octane/T929_Neo_Bowser_City/T929_Neo_Bowser_City_zoneInfo_mx.lng')

    def test_only_zone_texts_are_renamed(self):
        rename = tc.renamer('T114_Sewer_Speedway', 'T929_Neo_Bowser_City')
        self.assertEqual(rename('T114_Sewer_Speedway_zoneInfo_en'), 'T929_Neo_Bowser_City_zoneInfo_en')
        self.assertEqual(rename('<build>project:/temporary/octane/data/ps4/output/maps/Octane/T114_Sewer_Speedway/'
                                'T114_Sewer_Speedway_zoneInfo_de.lng'),
                         '<build>project:/temporary/octane/data/ps4/output/maps/Octane/T929_Neo_Bowser_City/'
                         'T929_Neo_Bowser_City_zoneInfo_de.lng')
        # the source track's other pieces it still uses (minimap, icon) keep their names
        self.assertEqual(rename('T114_Sewer_Speedway_Minimap_materials'), 'T114_Sewer_Speedway_Minimap_materials')


class BackgroundTests(unittest.TestCase):
    def test_a_flat_block_is_one_colour(self):
        import season_art
        block = tc.bc1_block([bytes([128, 64, 32])] * 16)
        self.assertEqual(set(season_art.decode_colours(block)), {season_art.rgb565(season_art.to565((128, 64, 32)))})

    def test_opaque_bc3_rows_from_the_bottom_up(self):
        import season_art
        width, height = 8, 8
        rgba = b''.join(bytes([255, 255, 255, 255] if y < 4 else [0, 0, 0, 255]) for y in range(height) for _x in range(width))
        out = tc.bc3_picture(width, height, rgba)
        across, down = season_art.block_grid(width, height)
        self.assertEqual(len(out), across * down * 16)
        top = out[season_art.tiled_index(0, 0, across) * 16:][:16]
        bottom = out[season_art.tiled_index(0, 1, across) * 16:][:16]
        self.assertEqual(top[:2], bytes([255, 255]))     # opaque
        # the picture's top (white) is stored last: block row 1
        self.assertEqual(season_art.decode_colours(top[8:])[0], (0, 0, 0))
        self.assertEqual(season_art.decode_colours(bottom[8:])[0], (255, 255, 255))


class IconTests(unittest.TestCase):
    def test_a_white_icon_in_the_games_bc3_layout(self):
        import season_art
        w = h = 100
        rgba = bytearray(w * h * 4)
        for y in range(h):
            for x in range(w):
                rgba[(y * w + x) * 4:(y * w + x) * 4 + 4] = b'\xff\xff\xff' + bytes([255 if x < 50 else 0])
        blocks = tc.bc3_icon(w, h, bytes(rgba))
        across, down = season_art.block_grid(w, h)
        self.assertEqual(len(blocks), across * down * 16)          # 16384, as the game's 100x100 icons
        left = season_art.tiled_index(0, 0, across) * 16
        right = season_art.tiled_index(20, 0, across) * 16
        self.assertEqual(blocks[left:left + 2], b'\xff\xff')        # opaque block
        self.assertEqual(blocks[right:right + 2], b'\x00\x00')      # transparent block
        self.assertEqual(blocks[left + 8:left + 16], b'\xff\xff\xff\xff\x00\x00\x00\x00')   # white


class DownloadTests(unittest.TestCase):
    def settings(self, root, text):
        path = Path(root) / 'bbport.ini'
        path.write_text(text, encoding='utf-8')
        return path

    def test_where_the_tracks_are(self):
        with tempfile.TemporaryDirectory() as root:
            self.assertEqual(tc.content_url(self.settings(root, 'online_server=129.151.105.177\n')),
                             'http://129.151.105.177:8094/content/')
            self.assertEqual(tc.content_url(self.settings(root, 'online_server=octr.ryu7w7.xyz\n')),
                             'https://octr.ryu7w7.xyz/content/')
            self.assertEqual(tc.content_url(self.settings(root, 'online_server=x\ncontent_url=http://h/c\n')),
                             'http://h/c/')

    def test_manifest_paths_stay_in_their_folder(self):
        for good in ('track.json', 'archives/t929_neo_bowser_city.pak'):
            self.assertTrue(tc.FILE_PATH.match(good), good)
        for bad in ('../x', '/etc/passwd', 'archives/../../x', 'a\\b', 'C:/x', ''):
            self.assertFalse(tc.FILE_PATH.match(bad) and '..' not in bad, bad)

    def test_a_manifest_lists_every_file(self):
        with tempfile.TemporaryDirectory() as root:
            package(root)
            m = tc.manifest_of(root)
            self.assertEqual(m['format'], 1)
            self.assertEqual(sorted(f['path'] for f in m['tracks'][0]['files']),
                             ['archives/t929_neo_bowser_city.pak', 'archives/update3.pak', 'track.json'])


class _Quiet(SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


class MirrorTests(unittest.TestCase):
    """The files come from the manifest's mirrors (Cloudflare R2), then from the server that gave the list."""

    def serve(self, directory):
        server = ThreadingHTTPServer(('127.0.0.1', 0), partial(_Quiet, directory=str(directory)))
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return f'http://127.0.0.1:{server.server_address[1]}/'

    def published(self, root, damaged=False):
        """A web folder: <id>/<files> and manifest.json, as the server's /content/."""
        source = Path(root) / 'source'
        folder = package(source)
        web = Path(root) / ('damaged' if damaged else 'web')
        shutil.copytree(folder, web / 'neo_bowser_city')
        if damaged:
            (web / 'neo_bowser_city' / 'archives' / 'update3.pak').write_bytes(b'y')
        return source, web

    def sync_with(self, root, server, mirrors):
        source, web = self.published(root)
        manifest = tc.manifest_of(source)
        manifest['mirrors'] = mirrors
        (web / 'manifest.json').write_text(json.dumps(manifest), encoding='utf-8')
        settings = Path(root) / 'bbport.ini'
        settings.write_text(f'content_url={server(web)}\n', encoding='utf-8')
        out, said = Path(root) / 'got', []
        changed = tc.sync(settings, out, log=said.append)
        return out, said, changed, web

    def test_a_mirror_is_used_first(self):
        with tempfile.TemporaryDirectory() as root:
            _, mirror_web = self.published(Path(root) / 'm')
            mirror = self.serve(mirror_web)
            out, said, changed, _ = self.sync_with(root, self.serve, [mirror])
            self.assertEqual(changed, ['neo_bowser_city'])
            self.assertFalse(any('next source' in s for s in said), said)

    def test_the_old_folder_of_a_renamed_track_goes(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as root:
            source, web = self.published(root)
            (web / 'manifest.json').write_text(json.dumps(tc.manifest_of(source)), encoding='utf-8')
            settings = Path(root) / 'bbport.ini'
            settings.write_text(f'content_url={self.serve(web)}\n', encoding='utf-8')
            out, renames = Path(root) / 'got', {'old_name': 'neo_bowser_city', 'neo_bowser_city': 'not_listed'}
            for name in ('old_name', 'by_hand'):
                (out / 'tracks' / name).mkdir(parents=True)
                (out / 'tracks' / name / 'track.json').write_text('{}', encoding='utf-8')
            with patch.object(tc, 'RENAMED', renames):
                tc.sync(settings, out, log=lambda s: None)
            self.assertEqual(sorted(p.name for p in (out / 'tracks').iterdir()), ['by_hand', 'neo_bowser_city'])

    def test_a_retired_track_goes_and_does_not_come(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as root:
            source, web = self.published(root)
            manifest = tc.manifest_of(source)
            manifest['tracks'].append({'id': 'gone', 'version': '1', 'files': [{'path': 'a.pak', 'size': 1, 'sha256': '0' * 64}]})
            (web / 'manifest.json').write_text(json.dumps(manifest), encoding='utf-8')
            settings = Path(root) / 'bbport.ini'
            settings.write_text(f'content_url={self.serve(web)}\n', encoding='utf-8')
            out = Path(root) / 'got'
            for name in ('gone', 'gone_by_hand'):
                (out / 'tracks' / name).mkdir(parents=True)
                (out / 'tracks' / name / 'track.json').write_text('{}', encoding='utf-8')
            (out / 'tracks' / 'gone' / tc.SYNC_STATE).write_text('{}', encoding='utf-8')
            with patch.object(tc, 'RETIRED', {'gone', 'gone_by_hand'}):
                self.assertEqual(tc.sync(settings, out, log=lambda s: None), ['neo_bowser_city'])
                self.assertEqual(sorted(p.name for p in (out / 'tracks').iterdir()), ['gone_by_hand', 'neo_bowser_city'])
                self.assertNotIn('gone', [t['id'] for t in tc.verify(settings, out, log=lambda s: None)['tracks']])

    def test_a_track_for_newer_versions(self):
        """"newer" in the server's list: used by the versions with its leaderboards; not in "tracks", all that older ones read."""
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as root:
            source, web = self.published(root)
            manifest = tc.manifest_of(source, newer=['neo_bowser_city'])
            self.assertEqual(manifest['tracks'], [])
            self.assertEqual(manifest['newer'][0]['zone'], 't929_neo_bowser_city')
            with self.assertRaises(ValueError):
                tc.manifest_of(source, newer=['neo_bowser_city', 'not_here'])
            (web / 'manifest.json').write_text(json.dumps(manifest), encoding='utf-8')
            settings = Path(root) / 'bbport.ini'
            settings.write_text(f'content_url={self.serve(web)}\n', encoding='utf-8')
            out, unknown = Path(root) / 'got', Path(root) / 'unknown'
            self.assertEqual(tc.sync(settings, out, log=lambda s: None), ['neo_bowser_city'])
            self.assertEqual([m['id'] for _f, m in tc.packages(out)], ['neo_bowser_city'])
            self.assertEqual(tc.newer_zones(out), ['t929_neo_bowser_city'])
            self.assertEqual([t['id'] for t in tc.verify(settings, out, log=lambda s: None)['tracks']], ['neo_bowser_city'])
            with patch.object(tc, 'STATISTICS', {}):    # a version from before the track
                self.assertEqual(tc.sync(settings, unknown, log=lambda s: None), [])
                self.assertFalse((unknown / 'tracks').exists())
                with self.assertRaises(ValueError):
                    tc.manifest_of(source, newer=['neo_bowser_city'])

    def test_a_dead_or_damaged_mirror_falls_back_to_the_server(self):
        with tempfile.TemporaryDirectory() as root:
            _, bad_web = self.published(Path(root) / 'b', damaged=True)
            mirrors = ['http://127.0.0.1:9/', self.serve(bad_web)]
            out, said, changed, _ = self.sync_with(root, self.serve, mirrors)
            self.assertEqual(changed, ['neo_bowser_city'])
            self.assertTrue(any('arrived damaged' in s for s in said), said)
            self.assertEqual((out / 'tracks' / 'neo_bowser_city' / 'archives' / 'update3.pak').read_bytes(), b'x')

    def test_a_mirror_without_the_file_is_passed_over_quietly(self):
        with tempfile.TemporaryDirectory() as root:
            _, full = self.published(Path(root) / 'm')
            part = Path(root) / 'part'
            shutil.copytree(full, part)
            (part / 'neo_bowser_city' / 'archives' / 'update3.pak').unlink()
            out, said, changed, _ = self.sync_with(root, self.serve, [self.serve(part), self.serve(full)])
            self.assertEqual(changed, ['neo_bowser_city'])
            self.assertFalse(any('next source' in s or 'Not Found' in s for s in said), said)
            self.assertEqual((out / 'tracks' / 'neo_bowser_city' / 'archives' / 'update3.pak').read_bytes(), b'x')

    def test_mirrors_work_with_the_server_down(self):
        with tempfile.TemporaryDirectory() as root:
            _, mirror_web = self.published(Path(root) / 'm')
            mirror = self.serve(mirror_web)
            source = Path(root) / 'source'
            package(source)
            manifest = tc.manifest_of(source, [mirror])
            out = Path(root) / 'got'
            out.mkdir()
            (out / tc.MANIFEST_COPY).write_text(json.dumps(manifest), encoding='utf-8')   # the last list had
            settings = Path(root) / 'bbport.ini'
            settings.write_text('content_url=http://127.0.0.1:9/\n', encoding='utf-8')
            self.assertEqual(tc.sync(settings, out, log=lambda s: None), ['neo_bowser_city'])

    def test_only_web_addresses_are_mirrors(self):
        m = {'mirrors': ['https://pub-1.r2.dev/', 'file:///etc/', 'https://x/../', 'ftp://a/', 'https://cdn.example.com/c/']}
        self.assertEqual(tc.sources(m, 'http://1.2.3.4:8094/content/'),
                         ['https://pub-1.r2.dev/', 'https://cdn.example.com/c/', 'http://1.2.3.4:8094/content/'])
        with self.assertRaises(ValueError):
            tc.manifest_of(tempfile.gettempdir() + '/none', ['file:///x/'])


class HiddenFileTests(unittest.TestCase):
    def test_hidden_entries_leave_a_sorted_index(self):
        import struct
        import archive_patch
        names = ['shaders/standard.igz', 'maps/x.igz', 'loosedata/presets/cutscenepresets.igz']
        hashes = sorted(archive_patch.path_hash(n) for n in names)
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / 'level.pak'
            header = bytearray(tc.INDEX)
            struct.pack_into('<I', header, 0xc, len(hashes))
            path.write_bytes(bytes(header) + struct.pack(f'<{len(hashes)}I', *hashes))
            ranges = tc.hidden_ranges(path, names[0::2])
            for offset, data in ranges:
                hashes[(offset - tc.INDEX) // 4], = struct.unpack('<I', data)
            self.assertEqual(len(ranges), 2)
            self.assertEqual(hashes, sorted(hashes))
            self.assertNotIn(archive_patch.path_hash(names[0]), hashes)
            self.assertNotIn(archive_patch.path_hash(names[2]), hashes)
            self.assertIn(archive_patch.path_hash(names[1]), hashes)


class AreaNameTests(unittest.TestCase):
    @unittest.skipUnless(__import__('os').environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
    def test_the_intro_area_is_the_new_tracks_area(self):
        # the line under the name in the race intro: Power Charged in every language, not the source track's area
        import os
        import re
        from racer_registry import File
        pattern = re.compile(r'maps/octane/t114_sewer_speedway/t114_sewer_speedway_zoneinfo_([a-z]+)\.lng\Z')
        texts = tc.newest(os.environ['BB_TEST_GAME'], pattern)
        self.assertTrue(texts)
        for _low, (_full, _logical, data) in texts.items():
            z = File(tc.with_name(data, 'Neo Bowser City', lambda s: s))
            fields = {z.handle(z.u32(o + 0x20))[0]: z.string_at(o + 0x10)
                      for o in z.items(z.find('igLocalizedStringDataList'))}
            self.assertEqual(fields['CZoneInfo::_displayName'], 'Neo Bowser City')
            self.assertEqual(fields[tc.AREA_NAME_FIELD], tc.AREA_TITLE)


class JoinedAreaTests(unittest.TestCase):
    @unittest.skipUnless(__import__('os').environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
    def test_a_mods_area_of_the_same_title_is_joined(self):
        # a track mod with its own "Power Charged" area: one area, the port's tracks first, the mod's after them
        import os
        from racer_registry import File
        menu = File(tc.newest(os.environ['BB_TEST_GAME'], {tc.SELECT})[tc.SELECT][2])
        kind, owner, field, _area, name = tc.AREAS[tc.SELECT]
        areas = menu.items(menu.ref(menu.find(owner) + field))
        names = {o: n for n, o in menu.roots()[2]}
        game, mods, ours = len(areas), menu.items(areas[0])[:1], menu.items(areas[1])[:1]
        tc.add_area(menu, tc.SELECT, mods)                      # the mod's: another name, its title in the menu
        area = menu.items(menu.ref(menu.find(owner) + field))[-1]
        root_names = menu.roots()[1]
        at = menu.ref(root_names + 0x20) + 16 * (menu.u32(root_names + 0xC) - 1)
        menu.set_u64(at, menu.string_index('LevelList_Custom1'))
        menu.set_u64(area + tc.AREA_TITLE_TEXT, menu.string_index(tc.AREA_TITLE))
        menu.add_site('RSTT', area + tc.AREA_TITLE_TEXT)
        tc.add_area(menu, tc.SELECT, ours)
        built = File(menu.build())
        areas = built.items(built.ref(built.find(owner) + field))
        self.assertEqual(len(areas), game + 1)
        self.assertEqual({o: n for n, o in built.roots()[2]}[areas[-1]], name)
        level = lambda z, o: z.string_at(o + 0x10)
        self.assertEqual([level(built, o) for o in built.items(areas[-1])], [level(menu, o) for o in ours + mods])
        self.assertEqual(len(names), len(menu.roots()[2]) - 1)


class LevelFileTests(unittest.TestCase):
    """track.json level_files: the registration's copy replaces the level archive's (Baku's intro icon)."""

    def archive(self, path, files):
        from graphics_tab import write_archive

        class Template:
            flags = 1
        write_archive(path, [(name, name, 0, data) for name, data in files.items()], Template())

    def test_the_registration_copy_replaces_the_level_one(self):
        import os
        from unittest.mock import patch
        import archive_patch
        from graphics_tab import Archive
        material = 'materialinstances/UI/T506_Luminous_Minimap_materials.igz'
        with tempfile.TemporaryDirectory() as root:
            folder = package(root, level_files=[material], name_source='')
            self.archive(folder / 'archives' / 'update3.pak', {material: b'new material'})
            level = folder / 'archives' / 't929_neo_bowser_city.pak'
            self.archive(level, {material: b'old material', 'maps/other.igz': b'other'})
            (Path(root) / 'game' / 'archives').mkdir(parents=True)
            with patch.dict(os.environ, {'BB_CONTENT_DIR': root}):
                found = tc.prepare(Path(root) / 'game', Path(root) / 'out', None, {}, {})
            target = found['/app0/archives/t929_neo_bowser_city.pak']
            a = Archive(level)
            try:
                index = {a.logical(i): i for i in range(len(a.names))}
                count = len(a.names)
            finally:
                a.f.close()
            self.assertEqual(archive_patch.replaced_entry(level, count, index[material], target), b'new material')
            self.assertIsNone(archive_patch.replaced_entry(level, count, index['maps/other.igz'], target))

    def test_a_level_file_missing_from_the_registration_is_refused(self):
        import os
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as root:
            folder = package(root, level_files=['materialinstances/ui/missing.igz'])
            self.archive(folder / 'archives' / 'update3.pak', {'maps/x.igz': b'x'})
            (Path(root) / 'game' / 'archives').mkdir(parents=True)
            with patch.dict(os.environ, {'BB_CONTENT_DIR': root}), self.assertRaises(ValueError):
                tc.prepare(Path(root) / 'game', Path(root) / 'out', None, {}, {})


class PackageTests(unittest.TestCase):
    def test_a_package_is_found(self):
        with tempfile.TemporaryDirectory() as root:
            package(root)
            found = tc.packages(root)
            self.assertEqual([m['id'] for _f, m in found], ['neo_bowser_city'])
            self.assertEqual(tc.zone(found[0][1]), 't929_neo_bowser_city')
            self.assertEqual([p.as_posix() for p, _s in tc.level_archives(root)],
                             ['archives/t929_neo_bowser_city.pak'])

    def test_a_renamed_track_is_used_once(self):
        with tempfile.TemporaryDirectory() as root:
            new = package(root)
            m = json.loads((new / 'track.json').read_text(encoding='utf-8'))
            renamed = Path(root) / 'tracks' / 'neo_cortex_city'
            shutil.copytree(new, renamed)
            m['id'] = 'neo_cortex_city'
            (renamed / 'track.json').write_text(json.dumps(m), encoding='utf-8')
            ids = lambda: [m['id'] for _f, m in tc.packages(root)]
            self.assertEqual(ids(), ['neo_cortex_city'])
            for listed in ('neo_bowser_city', 'neo_cortex_city'):
                (Path(root) / tc.MANIFEST_COPY).write_text(json.dumps({'tracks': [{'id': listed}]}), encoding='utf-8')
                self.assertEqual(ids(), [listed])

    def test_broken_packages_are_skipped(self):
        for changes in ({'level': 'crash_cove'}, {'id': '../x'}, {'archives': ['archives/missing.pak']},
                        {'archives': ['../outside.pak']}):
            with tempfile.TemporaryDirectory() as root:
                package(root, **changes)
                self.assertEqual(tc.packages(root), [], changes)

    def test_no_content_no_entries(self):
        with tempfile.TemporaryDirectory() as root:
            self.assertEqual(tc.entries(root, root), [])
            self.assertEqual(tc.packages(root), [])



class MappedListTests(unittest.TestCase):
    """newest() takes the track lists of a mod's update archive given by the launch's file map (Colonel420 and
    el3asheq: it looked only in the game folder, so a track mod's tracks left the menu)."""

    class _Menu:
        # stands in for the archive reader only: a file starting with '+' holds the track menu
        def __init__(self, file):
            self.f = Path(file).open('rb')
            self.names = [('menu', tc.GUI)] if self.f.read(1) == b'+' else []

        def logical(self, i):
            return self.names[i][1]

        def read(self, i):
            return self.f.read()

    def menu(self, physical, mapped):
        from unittest.mock import patch
        import mod_file_paths
        with tempfile.TemporaryDirectory() as d:
            root = Path(d).resolve()
            archives = root / 'game' / 'archives'
            archives.mkdir(parents=True)
            (archives / 'update2.pak').write_bytes(b'+base')
            for n, data in physical.items():
                (archives / f'update{n}.pak').write_bytes(data)
            files = {}
            for n, data in mapped.items():
                (root / f'mapped-{n}.pak').write_bytes(data)
                files[f'archives/update{n}.pak'] = root / f'mapped-{n}.pak'
            with patch.object(mod_file_paths, 'records', return_value=(root / 'game', files)), \
                    patch.object(tc, 'mod_assets', return_value={}), patch.object(tc, 'Archive', self._Menu):
                return tc.newest(root / 'game', {tc.GUI})[tc.GUI][2]

    def test_lists_come_from_the_newest_archive(self):
        self.assertEqual(self.menu({}, {}), b'base')
        self.assertEqual(self.menu({3: b'+physical'}, {}), b'physical')
        self.assertEqual(self.menu({}, {3: b'+mapped'}), b'mapped')
        self.assertEqual(self.menu({3: b'+old'}, {3: b'+mapped'}), b'mapped')
        self.assertEqual(self.menu({}, {3: b'+mapped', 4: b'-'}), b'mapped')
        self.assertEqual(self.menu({}, {3: b'+earlier', 4: b'+later'}), b'later')
        self.assertEqual(self.menu({}, {4: b'+later'}), b'base')   # update3 missing: update4 is not loaded


if __name__ == '__main__':
    unittest.main()
