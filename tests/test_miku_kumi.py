"""Kumi-Kumi in the port's content package (tools/miku_kumi.py); needs the game (BB_TEST_GAME)."""
from paths import ROOT
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'tools'))
import miku_kumi  # noqa: E402
import miku_update  # noqa: E402
from graphics_tab import Archive, write_archive  # noqa: E402
from racer_registry import File  # noqa: E402


class ArchiveTests(unittest.TestCase):
    def archive(self, folder, files):
        class Template:
            flags = 0
        path = Path(folder) / 'a.pak'
        write_archive(path, files, Template)
        return path

    def test_files_are_replaced_and_added_and_the_rest_stays(self):
        with tempfile.TemporaryDirectory() as tmp:
            for numbered in (True, False):
                path = self.archive(tmp, [('out/a.igz', 'a.igz', 0, b'one'), ('out/B.igz', 'B.igz', 1 << 8, b'two'),
                                          ('out/c.igz', 'c.igz', -256, b'three')])
                miku_kumi.with_files(path, {'b.igz': b'new', 'd.igz': b'four'}, lambda s: None, 'a', numbered)
                archive = Archive(path)
                try:
                    got = {archive.logical(i): (archive.names[i][0], archive.infos[i][1], archive.read(i))
                           for i in range(len(archive.names))}
                finally:
                    archive.f.close()
                self.assertEqual({p: g[2] for p, g in got.items()},
                                 {'a.igz': b'one', 'B.igz': b'new', 'c.igz': b'three', 'd.igz': b'four'})
                self.assertEqual(got['d.igz'][0], 'out/d.igz')
                if numbered:
                    self.assertEqual({p: g[1] for p, g in got.items()},
                                     {'a.igz': 0, 'B.igz': 256, 'c.igz': -256, 'd.igz': 512})
                else:
                    self.assertEqual(sorted(g[1] for g in got.values()), [0, 256, 512, 768])


class UpdateTests(unittest.TestCase):
    def test_the_archives_of_her_package(self):
        where = miku_update.archive_of
        for name in ('drivermiku.pak', 'cutscenedrivermiku.pak', 'drivermiku_outfit_diva_materials.pak',
                     'drivermiku_outfit_christmas_cutscene_skins.pak', 'update4.pak'):
            self.assertEqual(where(name), 'archives/' + name)
        self.assertEqual(where('update2.pak'), 'update2.pak')           # the game's own, changed file by file
        for name in ('update.pak', 'drivercoco.pak', 'drivermiku_outfit_../x.pak', 'docs', ''):
            self.assertIsNone(where(name), name)

    def test_a_file_of_ours_gives_way_only_when_it_is_named(self):
        sha = miku_kumi.sha
        files, have = {'a/Run.hka': (b'seven', sha(b'one'))}, {'a/run.hka': sha(b'six')}
        with self.assertRaises(ValueError):
            miku_update.wanted(files, have)
        with self.assertRaises(ValueError):
            miku_update.wanted(files, have, [sha(b'five')])
        self.assertEqual(miku_update.wanted(files, have, [sha(b'six')]), {'a/Run.hka': b'seven'})

    def test_a_file_goes_only_in_the_place_of_the_one_it_was_made_from(self):
        sha = miku_kumi.sha
        files = {'a/New.igz': (b'new', None), 'a/There.igz': (b'there', sha(b'old')), 'a/Old.igz': (b'fixed', sha(b'old'))}
        have = {'a/there.igz': sha(b'there'), 'a/old.igz': sha(b'old')}
        self.assertEqual(miku_update.wanted(files, have), {'a/New.igz': b'new', 'a/Old.igz': b'fixed'})
        with self.assertRaisesRegex(ValueError, 'another file'):
            miku_update.wanted(files, {**have, 'a/old.igz': sha(b'changed by us')})


@unittest.skipUnless(os.environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
class ListTests(unittest.TestCase):
    def test_rows_go_before_theirs_and_the_others_keep_their_order(self):
        archive = Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / 'update2.pak')
        try:
            data = next(archive.read(i) for i in range(len(archive.names))
                        if archive.logical(i).lower() == miku_kumi.PERMANENT.lower())
        finally:
            archive.f.close()
        old = miku_kumi.rows(File(data))[0]
        new = [('texture', 'textures/new_picture.igz'), ('model', 'models/new_model.igz')]
        out = miku_kumi.with_rows(data, new, old[20][1])
        self.assertEqual(miku_kumi.rows(File(out))[0], old[:20] + new + old[20:])
        with self.assertRaisesRegex(ValueError, 'already'):
            miku_kumi.with_rows(out, new, old[20][1])


    def test_the_sounds_go_before_their_bank_and_only_once(self):
        archive = Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / 'update2.pak')
        try:
            data = next(archive.read(i) for i in range(len(archive.names))
                        if archive.logical(i).lower() == miku_kumi.PERMANENT.lower())
        finally:
            archive.f.close()
        old = miku_kumi.rows(File(data))[0]
        new = [('sound_sample', 'sound_samples/hers.igz')]
        out = miku_update.merged(data, new)
        listed = miku_kumi.rows(File(out))[0]
        at = [p for _k, p in listed].index(miku_update.BANK)
        self.assertEqual(listed[at - 1], new[0])
        self.assertEqual([r for r in listed if r not in new], old)
        self.assertEqual(miku_update.merged(out, new), out)


if __name__ == '__main__':
    unittest.main()
