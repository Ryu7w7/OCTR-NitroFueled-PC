"""The results screen goes on after the popup of the rewards reached (tools/gp_menu.py results): needs BB_TEST_GAME."""
from paths import ROOT
import os
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(ROOT / 'tools'))
import gp_menu  # noqa: E402
from archive_reader import Archive  # noqa: E402
from racer_registry import File  # noqa: E402


@unittest.skipUnless(os.environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
class ResultsScreenTests(unittest.TestCase):
    def script(self, name):
        archive = Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / name)
        entry = next(f for f in archive.files if f['path'].replace('\\', '/').lower() == gp_menu.RESULTS.lower())
        return bytes(archive.extract(entry))

    def function(self, f, node):
        return f.handle(f.u32(node + 0x38))[0]

    def test_closing_the_popup_turns_the_controls_on_offline_only(self):
        data = self.script('update2.pak')
        was, f = File(data), File(gp_menu.results(data, self.script('update.pak')))
        before = was.items(gp_menu.one(was, 'Octane_AAR_GrandPrixReport_Root__delegators'))
        after = f.items(gp_menu.one(f, 'Octane_AAR_GrandPrixReport_Root__delegators'))
        self.assertEqual(after[:-1], before)
        delegator = after[-1]
        self.assertEqual(f.handle(f.u32(delegator + 0x18))[0], 'CGuiEventProgressionRewardClosed')
        listener = next(o for o, t in f.typed.items() if t == 'igGuiVscMessageEntryPointNode' and o >= len(was.data))
        seen = f.ref(listener + 0x30)
        self.assertEqual(self.function(f, seen), 'COctaneGrandPrixNodes::setNitroPointsRewardsViewed_VSC')
        online = f.ref(seen + 0x28)
        self.assertEqual(self.function(f, online), 'CNetworkNodes::isInNetworkGame2_VSC')
        yes, no = f.items(f.ref(online + 0x30))
        self.assertEqual(yes, 0)
        self.assertEqual(self.function(f, no), 'CGuiNodes::enableControls_VSC')
        self.assertEqual(f.ref(no + 0x28), 0)

    def test_not_twice(self):
        first = self.script('update.pak')
        with self.assertRaises(ValueError):
            gp_menu.results(first, first)


if __name__ == '__main__':
    unittest.main()
