"""Cache keys of the launch steps stay the same from one mod launch to the next (11/12: every start rebuilt them)."""
from paths import ROOT  # noqa: F401  (puts scripts/ on the path)
import tempfile
import unittest
from pathlib import Path


class ViewCacheKeyTests(unittest.TestCase):
    def test_two_views_of_the_same_game_give_the_same_keys(self):
        # With any mod or the port's new tracks the game is a view in a new folder each launch (scripts/mods.py):
        # the Online UI, Time Trial references, speed, item and playlist overlays, GCN shaders and the graphics
        # tab keyed on its path (and on the hard links' creation time) and were all built again at every start.
        import mods, speed_mode, tt_reference, gcn_shaders, mod_file_paths
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game = root / 'game'
            (game / 'archives').mkdir(parents=True)
            (game / 'eboot.bin').write_bytes(b'EBOOT')
            (game / 'archives/update2.pak').write_bytes(b'U2')
            (game / 'archives/t111_crash_cove.pak').write_bytes(b'TRACK')
            level = root / 't929.pak'
            level.write_bytes(b'LEVEL')
            first = mods.build_overlay(game, root / 'out', [], [(Path('archives/t929.pak'), level)])
            second = mods.build_overlay(game, root / 'out', [], [(Path('archives/t929.pak'), level)])
            self.assertNotEqual(first, second)
            self.assertEqual(speed_mode.stamp_of(first, []), speed_mode.stamp_of(second, []))
            self.assertEqual(tt_reference.source_stamp(first), tt_reference.source_stamp(second))
            paks = lambda view: sorted((view / 'archives').glob('*.pak'))
            self.assertEqual(gcn_shaders.stamp(paks(first)), gcn_shaders.stamp(paks(second)))
            self.assertEqual([mod_file_paths.file_stamp(p) for p in paks(first)],
                             [mod_file_paths.file_stamp(p) for p in paks(second)])
            # a changed game file still changes the keys
            before = tt_reference.source_stamp(first)
            (first / 'archives/t111_crash_cove.pak').unlink()
            (first / 'archives/t111_crash_cove.pak').write_bytes(b'TRACK, a new version')
            self.assertNotEqual(tt_reference.source_stamp(first), before)


if __name__ == '__main__':
    unittest.main()