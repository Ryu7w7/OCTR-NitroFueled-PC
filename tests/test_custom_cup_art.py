"""The custom Cups' pictures (scripts/custom_cup_art.py). The saved Cups' file and the grid need no game
files; the materials, the handles and the pictures use the game's own: BB_TEST_GAME names a game folder
(CUSA13795 1.21), without it those tests are skipped."""
from paths import ROOT  # noqa: F401  (scripts/ on the path)
import os
import tempfile
import unittest
from pathlib import Path

import archive_patch
import custom_cup_art as art
from archive_reader import Archive

GAME = os.environ.get('BB_TEST_GAME', '')
COVE, TEMPLE, BLUFF, PARK = ('octane/t111_crash_cove/t111_crash_cove', 'octane/t132_tiger_temple/t132_tiger_temple',
                             'octane/t141_blizzard_bluff/t141_blizzard_bluff', 'octane/t131_coco_park/t131_coco_park')


class SavedCupsTests(unittest.TestCase):
    """As src/runtime_custom_cups.c reads custom_cups.txt (the slots follow its order)."""

    def test_lines_as_the_runtime_reads_them(self):
        self.assertEqual(art.parse_line(f'  My  Cup |{COVE}| t132_tiger_temple |{BLUFF}|{PARK}\r\n'),
                         ('My Cup', [COVE, TEMPLE, BLUFF, PARK]))
        self.assertIsNone(art.parse_line(f'Cup|{COVE}|{COVE}|{BLUFF}|{PARK}'))      # a track twice
        self.assertIsNone(art.parse_line(f'Cup|{COVE}|{TEMPLE}|{BLUFF}'))           # three tracks
        self.assertIsNone(art.parse_line(f'Cup|{COVE}|{TEMPLE}|{BLUFF}|../x'))
        self.assertIsNone(art.parse_line(f' |{COVE}|{TEMPLE}|{BLUFF}|{PARK}'))       # no name
        self.assertEqual(art.clean_name('A' * 30 + 'é'), 'A' * 24)

    def test_the_file(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'custom_cups.txt'
            path.write_text('# Custom Cups: name|track|track|track|track (SacredFire)\n'
                            f'One|{COVE}|{TEMPLE}|{BLUFF}|{PARK}\nbroken line\n\n'
                            f'Two|{PARK}|{BLUFF}|{TEMPLE}|{COVE}\n', encoding='utf-8')
            self.assertEqual([name for name, _tracks in art.read_cups(path)], ['One', 'Two'])
            self.assertEqual(art.read_cups(Path(folder) / 'missing.txt'), [])
            self.assertEqual(art.cups_path(Path(folder) / 'bbport.ini'), path)

    def test_names(self):
        self.assertEqual(art.texture_path(3), 'textures/GuiStandard_diffuse,textures@!ui!Octane!RaceSelect!'
                                              'octane_ui_raceselect_bg_octrcustom3`tga,101.igz')
        self.assertEqual(art.material_name(15), 'LevelImage_OCTRCustom15')
        self.assertEqual(art.content_files([('textures/a.igz', 'x|y.igz')]), [])   # '|' separates the list


class GridTests(unittest.TestCase):
    """The grid in the texture's rows as stored (from the bottom up)."""

    @classmethod
    def setUpClass(cls):
        colours = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0)]
        cls.rgb = art.compose([art.Picture(4, 4, bytes(c) * 16) for c in colours])

    def pixel(self, x, y):
        at = (y * 1288 + x) * 3
        return tuple(self.rgb[at:at + 3])

    def test_cells_in_the_cups_track_order(self):
        # the screen's top left, top right, bottom left, bottom right: the stored bottom rows first
        self.assertEqual(self.pixel(300, 800), (255, 0, 0))
        self.assertEqual(self.pixel(950, 800), (0, 255, 0))
        self.assertEqual(self.pixel(300, 200), (0, 0, 255))
        self.assertEqual(self.pixel(950, 200), (255, 255, 0))

    def test_the_gaps_and_the_edge_are_the_ground(self):
        self.assertEqual(self.pixel(637, 0), art.GROUND)      # between the left and right cells
        self.assertEqual(self.pixel(503, 1079), art.GROUND)
        self.assertEqual(self.pixel(200, 492), art.GROUND)    # between the left cells
        self.assertEqual(self.pixel(1000, 525), art.GROUND)   # between the right cells
        self.assertEqual(self.pixel(1285, 1000), art.GROUND)  # right of the stored bottom right cell
        self.assertEqual(self.pixel(1285, 300), (255, 255, 0))  # the stored top right cell goes on

    def test_screen_rows_from_the_top_down(self):
        rgba = art.screen_rgba(bytes([1, 2, 3]) * 2 + bytes([4, 5, 6]) * 2, 2, 2)
        self.assertEqual(rgba, bytes([4, 5, 6, 255] * 2 + [1, 2, 3, 255] * 2))


@unittest.skipUnless(GAME and Path(GAME, 'archives', 'update2.pak').is_file(), 'BB_TEST_GAME not set')
class GameFilesTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        archive = Archive(Path(GAME, 'archives', 'update2.pak'))
        try:
            cls.blobs = {f['path'].lower(): bytes(archive.extract(f)) for f in archive.files
                         if f['path'].lower() in (art.MATERIALS, art.SYSTEM)}
        finally:
            archive.data.close()
            archive._file.close()

    def test_pictures_come_from_the_zone_data(self):
        sources = art.picture_sources(GAME, {'t504_october_spooky', 't111_crash_cove', 't999_nowhere'})
        self.assertEqual(set(sources), {'t504_october_spooky', 't111_crash_cove'})
        picture = art.Picture.from_texture(sources['t504_october_spooky'][1])
        self.assertEqual((picture.width, picture.height), (644, 540))
        # Nina's Nightmare's picture is not named after its track: its zone info says which it is
        levels = art.File(art.newest_files(GAME, {art.LEVEL_MATERIALS})[art.LEVEL_MATERIALS])
        self.assertTrue(art.material_image(levels, art.export(levels, 'LevelImage_ninasnightmare'))
                        .endswith('octane_ui_raceselect_bg_ninasnigthmare`tga,101'))

    def test_materials(self):
        g = art.File(art.with_materials(self.blobs[art.MATERIALS], [0, 7]))
        names = dict(g.roots()[2])
        for slot in (0, 7):
            material = names[art.material_name(slot)]
            self.assertEqual(g.typed[material], 'igGraphicsMaterial')
            self.assertEqual(art.material_image(g, material), art.image_name(slot))
            self.assertIn(f'textures:/{art.image_name(slot)}.igz', g.depends[1::2])
        self.assertTrue(art.material_image(g, names[art.TEMPLATE_MATERIAL]).endswith('_bg_wumpacup`tga,101'))
        from graphics_tab import fnv1a
        table = g.roots()[1]
        data = g.ref(table + 0x20)
        for i in range(g.u32(table + 0xC)):
            self.assertEqual(g.u32(data + 16 * i + 8), fnv1a(g.strings[g.u64(data + 16 * i)]))

    def test_handles_past_the_cup_lists_count(self):
        g = art.File(art.with_handles(self.blobs[art.SYSTEM], [0, 2]))
        cups = g.ref(g.find('CSystemData') + art.CUP_LIST)
        count, capacity = g.u32(cups + 0xC), g.u32(cups + 0x10)
        self.assertEqual((count, capacity), (16, 16 + art.SLOTS))
        self.assertEqual(g.u64(cups + 0x18) & 0xFFFFFFFF, 8 * capacity)
        tail = g.ref(cups + 0x20) + 8 * (capacity - art.SLOTS)
        for slot in range(art.SLOTS):
            cup = g.u64(tail + 8 * slot)
            if slot not in (0, 2):
                self.assertEqual(cup, 0)
                continue
            self.assertEqual(g.typed[cup], 'COctaneCupSelectDataList')
            self.assertEqual(g.string_at(cup + art.CUP_REF_NAME), f'OCTRCustom{slot}')
            self.assertEqual(g.handle(g.u32(cup + art.CUP_PICTURE)), (art.material_name(slot), art.NAMESPACE))
        # the game's Cups as they were
        first = g.items(cups)[0]
        self.assertEqual(g.handle(g.u32(first + art.CUP_PICTURE)), ('LevelImage_WumpaCup', art.NAMESPACE))
        with self.assertRaises(ValueError):    # not twice
            art.with_handles(g.build(), [0])

    def test_launch(self):
        with tempfile.TemporaryDirectory() as folder:
            cups = Path(folder) / 'custom_cups.txt'
            cups.write_text(f'Wumpa Again|{COVE}|{TEMPLE}|{BLUFF}|{PARK}\n', encoding='utf-8')
            out = Path(folder) / 'out'
            slots, files, slots_file = art.prepare(GAME, out, cups)
            self.assertEqual(slots, [0])
            self.assertEqual(files[0][0], art.texture_path(0))
            self.assertEqual(slots_file.read_text(encoding='utf-8'), f'0|Wumpa Again|{COVE}|{TEMPLE}|{BLUFF}|{PARK}\n')
            texture = Path(files[0][1]).read_bytes()
            template = art.newest_files(GAME, {art.GRID})[art.GRID]
            self.assertEqual(len(texture), len(template))
            self.assertIn(b'octane_ui_raceselect_bg_octrcup0.tga', texture)
            made = Path(files[0][1]).stat().st_mtime_ns
            self.assertEqual(art.prepare(GAME, out, cups)[1], files)     # kept
            self.assertEqual(Path(files[0][1]).stat().st_mtime_ns, made)
            archives = art.with_cups(GAME, out, slots, '')
            guest, patch = '/app0/archives/update2.pak', Path(archives)
            self.assertEqual(archive_patch.read(patch)[1], guest)
            pak = Path(GAME, 'archives', 'update2.pak')
            archive = Archive(pak)
            try:
                changed = {f['path'].lower(): archive_patch.replaced_entry(pak, len(archive.files), f['index'], patch)
                           for f in archive.files if f['path'].lower() in (art.MATERIALS, art.SYSTEM)}
            finally:
                archive.data.close()
                archive._file.close()
            self.assertIn(art.material_name(0), dict(art.File(changed[art.MATERIALS]).roots()[2]))
            self.assertIsNotNone(changed[art.SYSTEM])
            cups.write_text('', encoding='utf-8')     # no Cups: nothing left
            self.assertEqual(art.prepare(GAME, out, cups), ([], [], None))
            self.assertEqual(art.with_cups(GAME, out, [], ''), '')
            self.assertEqual([p for p in (out / art.FOLDER).iterdir()], [])


if __name__ == '__main__':
    unittest.main()
