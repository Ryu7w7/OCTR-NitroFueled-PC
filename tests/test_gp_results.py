"""The Grand Prix menus taken back from the first season (tools/gp_menu.py): needs BB_TEST_GAME."""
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
class FirstSeasonMenuTests(unittest.TestCase):
    def menu(self, name, path):
        archive = Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / name)
        entry = next(f for f in archive.files if f['path'].replace('\\', '/').lower() == path.lower())
        return bytes(archive.extract(entry))

    def both(self, path):
        return self.menu('update2.pak', path), self.menu('update.pak', path)

    def named(self, f):
        names = [n for n, _ in f.roots()[2]]
        self.assertEqual(len(names), len(set(names)))
        return dict(f.roots()[2])

    def every_reference_is_an_object(self, f):
        """no object refers to one that was replaced"""
        objects = set(f.typed)
        for o in objects:
            for at in range(o + 0x10, o + f.size(o), 8):
                if at in f.sites['ROFS'] and f.ref(at) in self.gone:
                    self.fail(f'{f.typed[o]} at {o:#x} refers to a replaced object')

    def test_report_has_the_behaviors_of_the_games_code(self):
        data, first = self.both(gp_menu.REPORT)
        now, was, f = File(data), File(first), File(gp_menu.report(data, first))
        names, old = self.named(f), self.named(was)
        self.assertEqual(set(names), set(old))
        self.gone = {o for o, t in was.typed.items() if t in gp_menu.GREW}
        self.assertEqual(len(f.typed), len(was.typed))
        self.every_reference_is_an_object(f)
        for kind, (at, before, size) in gp_menu.GREW.items():
            mine, theirs, its = (next(o for o, t in z.typed.items() if t == kind) for z in (f, now, was))
            self.assertEqual(f.size(mine), size)
            self.assertEqual(now.size(theirs), size)
            # the fields 1.21 also has are set as in its own report: those with a reference, by the object's name
            for z, o, shift in ((now, theirs, 0), (was, its, size - before)):
                for k in range(8, z.size(o), 8):
                    if o + k not in z.sites['ROFS']:
                        continue
                    there = k + (shift if k >= at else 0)
                    self.assertIn(mine + there, f.sites['ROFS'], f'{kind} +{k:#x}')
                    name = {v: n for n, v in z.roots()[2]}.get(z.ref(o + k))
                    if name:
                        self.assertEqual(names[name], f.ref(mine + there), f'{kind} +{k:#x}')
        for shown in ('Comp__GPNitroBar', 'Null_Asset_coin', 'Null_Asset_coin001', 'List_ChallengeCompleted'):
            self.assertFalse(f.u32(names[shown] + gp_menu.FLAGS) & gp_menu.HIDDEN, shown)

    def test_completed_challenges_are_shown(self):
        """the list's fields are where 1.21 reads them: both waits as its own, and the first season's five shown"""
        data, first = self.both(gp_menu.REPORT)
        now, f = File(data), File(gp_menu.report(data, first))
        its, mine = (next(o for o, t in z.typed.items() if t == gp_menu.CHALLENGES_SHOWN) for z in (now, f))
        self.assertEqual([f.u32(mine + at) for at in (0xC, 0x10)], [now.u32(its + at) for at in (0xC, 0x10)])
        self.assertEqual((now.u32(its + 0x14), f.u32(mine + 0x14)), (3, 5))

    def test_same_size_has_the_same_fields(self):
        """a type as large as in 1.21 has its references in the same places (its fields did not move)"""
        data, first = self.both(gp_menu.REPORT)
        now, f = File(data), File(gp_menu.report(data, first))

        def places(z):
            out = {}
            for o, t in z.typed.items():
                out.setdefault(t, set()).update(at - o for tag, at in z.sites_in(o, z.size(o)) if tag == 'ROFS')
            return out
        its, mine = places(now), places(f)
        moved = {t for t in mine if t in its and mine[t] != its[t]}
        # (the item of the positions' list has one more reference, in a field that 1.21 has empty)
        self.assertEqual(moved - {'CGuiBehaviorOctaneRaceRankingSelectItem'}, set())

    def test_report_is_made_once(self):
        data, first = self.both(gp_menu.REPORT)
        with self.assertRaises(ValueError):
            gp_menu.report(data, data)

    def test_frame_has_the_countdown(self):
        data, first = self.both(gp_menu.FRAME)
        was, f = File(data), File(gp_menu.frame(data, first))
        names = self.named(f)
        tabs, timer, line = (names[n] for n in ('Comp__Octane_Tab_Bar', 'Text_timer', 'Sprite_Separator'))
        self.assertEqual([f.ref(tabs + gp_menu.NEXT), f.ref(timer + gp_menu.NEXT)], [timer, line])
        self.assertEqual([f.ref(line + gp_menu.PREVIOUS), f.ref(timer + gp_menu.PREVIOUS)], [timer, tabs])
        self.assertEqual(f.ref(timer + 0x40), names['Root_placeable'])
        self.assertEqual(f.items(f.ref(names['Root_placeable'] + gp_menu.CHILDREN)).count(timer), 1)
        self.assertEqual(f.handle(f.u32(timer + 0x38)), ('timer', 'Octane_GrandPrix_Persistent'))
        behavior, = f.items(f.ref(timer + 0xE8))
        self.assertEqual(f.typed[behavior], 'igGuiVscBehavior')
        self.assertEqual(f.handle(f.u64(behavior + 0x20) & 0x7FFFFFFF)[0], 'Octane_GrandPrix_Time')
        self.assertEqual(f.u64(behavior + 0x48), 1)     # the season's time, not a group of challenges'
        self.assertEqual(f.ref(behavior + 0x18), behavior + 0x28)
        self.assertIn('Octane_GrandPrix_Time', f.depends[0::2])
        self.assertLess(len(was.typed), len(f.typed))

    def test_countdown_is_as_long_as_the_games_script_has_it(self):
        """1.21's own countdown (a group of challenges') has the same fields: the same length and texts"""
        def script(f):
            o, = (o for o, t in f.typed.items() if t == 'igGuiVscBehavior' and
                  f.handle(f.u64(o + 0x20) & 0x7FFFFFFF)[0] == gp_menu.TIMER_SCRIPT)
            size = gp_menu.extent(f, o) - o
            return size, {at - o: f.string_at(at) for tag, at in f.sites_in(o, size) if tag == 'RSTT'}
        mine = script(File(gp_menu.frame(*self.both(gp_menu.FRAME))))
        self.assertEqual(mine, script(File(self.menu('update2.pak', 'ui/Octane_GrandPrix_ChallengeList.igz'))))

    def test_texts(self):
        tables = [t.format('en') for t in gp_menu.FIRST_SEASON_TEXTS]
        for table in tables:
            self.assertIn(table.lower(), gp_menu.first_season_paths(['en']))
        data, first = self.both(gp_menu.FRAME_TEXTS.format('en'))
        f = File(data)
        gp_menu.timer_text(f, File(first))
        f = File(f.build())
        self.assertIn('Time', f.string_at(gp_menu.text_site(f, gp_menu.TIMER)))


if __name__ == '__main__':
    unittest.main()
