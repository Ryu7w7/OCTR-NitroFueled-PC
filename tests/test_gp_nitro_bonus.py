"""The Grand Prix season's "+X%" Nitro bonus (tools/gp_season.py); the game file checks need BB_TEST_GAME."""
from paths import ROOT
import os
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(ROOT / 'tools'))
import gp_season  # noqa: E402
from archive_reader import Archive  # noqa: E402
from racer_registry import File  # noqa: E402


class SeasonTests(unittest.TestCase):
    def test_bonus_items_are_the_seasons(self):
        season = gp_season.load()
        bonus = [n for group in season['nitro_bonus'].values() for n in group]
        self.assertTrue(bonus)
        self.assertLessEqual(set(bonus), set(gp_season.items(season)))
        self.assertEqual(len(bonus), len(set(bonus)))


@unittest.skipUnless(os.environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
class SystemDataTests(unittest.TestCase):
    def system(self):
        archive = Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / 'update2.pak')
        entry = next(f for f in archive.files if f['path'].replace('\\', '/').lower() == gp_season.SYSTEM.lower())
        return bytes(archive.extract(entry))

    def multipliers(self, data):
        f = File(data)
        lst = f.ref(f.find('CSystemData') + gp_season.MULTIPLIERS)
        found = {}
        for i in range(f.u32(lst + 0xC)):
            m = f.ref(f.ref(lst + 0x20) + 8 * i)
            items = f.ref(m + gp_season.MULTIPLIER_ITEMS)
            data = f.ref(items + 0x20) if f.u32(items + 0xC) else 0
            found.setdefault(f.u32(m + gp_season.PERCENT), []).extend(
                f.handle(f.u32(data + 8 * j))[0] for j in range(f.u32(items + 0xC)))
        return found

    def test_multipliers_added_and_the_games_kept(self):
        blob = self.system()
        self.assertEqual(self.multipliers(blob), {10: []})  # the game's own: 10% for no item
        season = {'nitro_bonus': {'25': ['GP8_Decal_CPN_02', 'SystemData_availableKarts_45'], '5': ['GP8_Decal_CPN_03']}}
        f = File(blob)
        gp_season.nitro_bonus(f, season)
        new = f.build()
        self.assertEqual(self.multipliers(new),
                         {10: [], 25: ['GP8_Decal_CPN_02', 'SystemData_availableKarts_45'], 5: ['GP8_Decal_CPN_03']})
        ids = {'GP8_Decal_CPN_02': 900, 'SystemData_availableKarts_45': 901, 'GP8_Decal_CPN_03': 902}
        fields = {e['item']: (e['field'], e['percent']) for e in gp_season.server_nitro_bonus(new, season, ids)}
        self.assertEqual(fields, {900: ('Decal', 25), 901: ('Kart', 25), 902: ('Decal', 5)})


if __name__ == '__main__':
    unittest.main()
