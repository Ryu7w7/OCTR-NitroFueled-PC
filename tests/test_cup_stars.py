"""The extra difficulties' cup stars (scripts/cup_stars.py); the game file checks need BB_TEST_GAME."""
from paths import ROOT  # noqa: F401
import contextlib
import os
import struct
import tempfile
import unittest
from pathlib import Path

import archive_patch
import cup_stars
from archive_reader import Archive
from igz_file import Igz, unpack_offsets


@contextlib.contextmanager
def opened(path):
    archive = Archive(path)
    try:
        yield archive
    finally:
        archive.data.close()
        archive._file.close()


def entry_of(archive):
    return next(f for f in archive.files if f['path'].lower() == cup_stars.ENTRY)


def placeables(blob):
    g = Igz(blob)
    for tag in ('RHND', 'RNEX'):
        if tag not in g.sites:
            g.sites[tag] = g.read_list(tag, unpack_offsets)
    return g, [off for off, kind in g.objects() if kind == 'igGuiPlaceable']


def children(g, off):
    table = g.u64(off + 0x48)
    return [g.u64(g.u64(table + 0x20) + 8 * i) for i in range(g.u32(table + 0x0c))] if table else []


class CupStarsTests(unittest.TestCase):
    def test_no_game_no_patch(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(cup_stars.prepare(d, d, {}), {})
            self.assertEqual(cup_stars.with_stars(d, d, ''), '')

    @unittest.skipUnless(os.environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
    def test_three_hidden_stars_in_the_stars_group(self):
        with opened(Path(os.environ['BB_TEST_GAME']) / 'archives' / 'update2.pak') as archive:
            blob = bytes(archive.extract(entry_of(archive)))
        new = cup_stars.add_stars(blob)
        g, items = placeables(new)
        marks = {off: struct.unpack_from('<f', g.data, off + 0x74)[0] for off in items}
        added = sorted((m, off) for off, m in marks.items() if cup_stars.MARK < m <= cup_stars.MARK + 3)
        self.assertEqual([m for m, _ in added], [2001.0, 2002.0, 2003.0])
        group = g.u64(added[0][1] + 0x40)
        kids = children(g, group)
        self.assertEqual(len(kids), 9)                       # the game's six and these three
        for _, off in added:
            self.assertIn(off, kids)
            self.assertEqual(g.u64(off + 0x40), group)
            self.assertTrue(g.u32(off + 0x0c) & 0x400)       # hidden until won
            self.assertEqual(g.u64(off + 0x48), 0)
        # drawn after the game's stars, before the group itself
        chain, at = [], g.u64(added[0][1] + 0x58)
        for _ in range(len(kids) + 2):
            chain.append(at)
            at = g.u64(at + 0x50)
            if at == group:
                break
        self.assertEqual(at, group)
        self.assertEqual(chain[-3:], [off for _, off in added])
        # a second pass refuses to add them again
        with self.assertRaises(ValueError):
            cup_stars.add_stars(new)

    @unittest.skipUnless(os.environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
    def test_older_copies_have_no_stars(self):
        with opened(Path(os.environ['BB_TEST_GAME']) / 'archives' / 'update.pak') as archive:
            blob = bytes(archive.extract(entry_of(archive)))
        with self.assertRaises(cup_stars.NoStars):
            cup_stars.add_stars(blob)

    @unittest.skipUnless(os.environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
    def test_patch_reads_back_and_is_kept(self):
        game = Path(os.environ['BB_TEST_GAME'])
        path = game / 'archives' / 'update2.pak'
        guest = '/app0/archives/update2.pak'
        with tempfile.TemporaryDirectory() as d, opened(path) as archive:
            made = cup_stars.prepare(game, d, {})
            self.assertEqual(list(made), [guest])
            entry = entry_of(archive)
            seen = archive_patch.replaced_entry(path, len(archive.files), entry['index'], made[guest])
            self.assertEqual(seen, cup_stars.add_stars(bytes(archive.extract(entry))))
            self.assertEqual(cup_stars.prepare(game, d, {}), made)   # kept

    @unittest.skipUnless(os.environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
    def test_over_a_base_patch(self):
        """The stars go over the copy a base patch (a layout's) has, and its other entries stay."""
        game = Path(os.environ['BB_TEST_GAME'])
        path = game / 'archives' / 'update2.pak'
        guest = '/app0/archives/update2.pak'
        with tempfile.TemporaryDirectory() as d, opened(path) as archive:
            entry = entry_of(archive)
            other = next(f for f in archive.files if f['index'] != entry['index'])
            g = Igz(bytes(archive.extract(entry)))
            star = next(off for off, kind in g.objects() if kind == 'igGuiPlaceable')
            struct.pack_into('<f', g.data, star + 0x60, 123.0)          # the base's own change
            layout = g.build()
            base = Path(d) / 'base.bbpatch'
            archive_patch.write_entries_patch(base, path, guest, {entry['index']: layout,
                                                                  other['index']: b'other entry'})
            made = cup_stars.prepare(game, Path(d) / 'out', {guest: base})
            seen = archive_patch.replaced_entry(path, len(archive.files), entry['index'], made[guest])
            self.assertEqual(seen, cup_stars.add_stars(layout))
            self.assertEqual(archive_patch.replaced_entry(path, len(archive.files), other['index'], made[guest]),
                             b'other entry')
            # a changed base makes the patch again
            archive_patch.write_entries_patch(base, path, guest, {other['index']: b'changed'})
            again = cup_stars.prepare(game, Path(d) / 'out', {guest: base})
            self.assertEqual(archive_patch.replaced_entry(path, len(archive.files), other['index'], again[guest]),
                             b'changed')


if __name__ == '__main__':
    unittest.main()
