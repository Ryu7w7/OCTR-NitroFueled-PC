"""The golden Wumpa event's odds (scripts/golden_odds.py); the game file checks need BB_TEST_GAME."""
from paths import ROOT  # noqa: F401
import os
import struct
import tempfile
import unittest
from pathlib import Path

import golden_odds
from archive_reader import Archive
from igz_file import Igz


class OddsTests(unittest.TestCase):
    def test_server_odds_or_default(self):
        self.assertEqual(golden_odds.chosen_odds({}), golden_odds.DEFAULT)
        self.assertEqual(golden_odds.chosen_odds({'BB_GOLDEN_ODDS': '1,0.2,0'}), (1.0, 0.2, 0.0))
        for wrong in ('1,0.2', '1,0.2,0,4', 'a,b,c', '1.5,0,0', '-0.1,0,0', ''):
            self.assertEqual(golden_odds.chosen_odds({'BB_GOLDEN_ODDS': wrong}), golden_odds.DEFAULT)

    def test_only_while_the_event_is_golden_wumpa(self):
        with tempfile.TemporaryDirectory() as d:
            for env in ({'BB_THEME': 'default'}, {'BB_THEME': 'halloween'},
                        {'BB_THEME': 'christmas', 'BB_HIDDEN_OBJECTS': '0'}):
                self.assertEqual(golden_odds.prepare(d, d, None, env, {}), {})
            # Golden Wumpa, but no game here: nothing made.
            self.assertEqual(golden_odds.prepare(d, d, None, {'BB_THEME': 'christmas'}, {}), {})

    @unittest.skipUnless(os.environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
    def test_the_games_file_gets_the_odds(self):
        archive = Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / 'update2.pak')
        entry = next(f for f in archive.files if f['path'].replace('\\', '/').lower().endswith(golden_odds.ENTRY))
        blob = bytes(archive.extract(entry))

        def odds(data):
            g = Igz(data)
            (off,) = [o for o, kind in g.objects() if kind == golden_odds.ODDS_TYPE]
            return tuple(round(struct.unpack_from('<f', g.data, off + f)[0], 4)
                         for f in (golden_odds.BASE, golden_odds.INCREMENT, golden_odds.THRESHOLD))
        self.assertEqual(odds(blob), (0.45, 0.03, 0.59))   # the game's own
        new = golden_odds.rebuild(blob, (1.0, 0.25, 0.0))
        self.assertEqual(odds(new), (1.0, 0.25, 0.0))
        self.assertEqual(len(new), len(blob))


if __name__ == '__main__':
    unittest.main()
