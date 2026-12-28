"""The Local Arcade's Crossworld button; needs the player's own 1.21 game (BB_TEST_GAME), USA or European."""
from paths import ROOT  # noqa: F401  (scripts/ in the path)
import os
import re
import unittest
from collections import Counter
from pathlib import Path

import arcade_crossworld as button
import graphics_tab
from racer_registry import File, NAMED


class ModeTests(unittest.TestCase):
    def test_the_program_knows_the_buttons_mode(self):
        source = (ROOT / 'src/runtime_crossworld.c').read_text(encoding='utf-8')
        self.assertEqual(int(re.search(r'ARCADE_MODE = (\d+)', source)[1]), button.MODE)

    def test_another_menu_is_refused(self):
        with self.assertRaises((ValueError, Exception)):
            button.button(b'\x01ZGI' + bytes(0x900))


@unittest.skipUnless(os.environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
class MenuTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        archive = graphics_tab.Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / 'update2.pak')
        try:
            i = next(i for i in range(len(archive.names)) if archive.logical(i).lower() == button.ASSET)
            cls.own = archive.read(i)
        finally:
            archive.f.close()
        cls.made = button.button(cls.own)

    def setUp(self):
        self.f = File(self.made)
        self.at = {n: o for n, o in self.f.roots()[2]}

    def item(self, name):
        f = self.f
        behaviors = f.items(f.ref(self.at[name] + button.PLACED_BEHAVIORS))
        return next(o for o in behaviors if f.typed[o] == 'CGuiBehaviorOctaneNavigationItem'), behaviors[1]

    def test_up_and_down_go_round_the_nine(self):
        f, seen = self.f, []
        here = self.at[button.FIRST]
        names = {o: n for n, o in self.at.items()}
        for _ in range(9):
            seen.append(names[here])
            item = self.item(names[here])[0]
            down = f.ref(item + button.DOWN)
            self.assertEqual(f.ref(self.item(names[down])[0] + button.UP), here)
            here = down
        self.assertEqual(here, self.at[button.FIRST])
        self.assertEqual(len(set(seen)), 9)
        self.assertEqual(seen[-1], button.NEW)

    def test_what_it_does(self):
        f = self.f
        item, script = self.item(button.NEW)
        single_item, single = self.item(button.FIRST)
        self.assertEqual((f.u32(script + button.RACE_MODE), f.u32(single + button.RACE_MODE)), (button.MODE, 1))
        self.assertEqual(f.string_at(item + button.TEXT), 'Warped')
        self.assertNotEqual(f.u32(item + button.ICON_AT), f.u32(single_item + button.ICON_AT))
        self.assertNotEqual(f.ref(item + button.IMAGE_AT), f.ref(single_item + button.IMAGE_AT))
        for place in (0x40, 0x48):      # the track selection, the menu's way out
            self.assertTrue(f.u32(script + place) & NAMED)
            self.assertEqual(f.handle(f.u32(script + place)), f.handle(f.u32(single + place)))

    def test_every_reference_leads_to_something_and_is_counted(self):
        f, was = self.f, File(self.own)
        now, before = (Counter(z.ref(s) for z_ in (z,) for s in z_.sites['ROFS']) for z in (f, was))
        for o, kind in f.objects():
            if kind == 'igGuiPlaceable':        # the game's are all two, whoever leads to them; more and the menu is never destroyed
                self.assertEqual(f.u32(o + 8) & 0x7FFFF, 2, hex(o))
            elif o in was.typed:
                self.assertEqual((f.u32(o + 8) & 0x7FFFF) - (was.u32(o + 8) & 0x7FFFF), now[o] - before[o], hex(o))
            else:
                self.assertEqual(f.u32(o + 8) & 0x7FFFF, now[o], hex(o))
        for site in f.sites['ROFS']:
            self.assertLess(f.ref(site), len(f.data))
        starts = sorted(f.typed)
        for a, b in zip(starts, starts[1:]):
            self.assertLessEqual(a + f.size(a), b)

    def test_the_order_of_drawing_has_both_ways(self):
        f = self.f
        here, seen = self.at[button.IMAGE], 0
        while f.ref(here + button.NEXT) and seen < 40:
            there = f.ref(here + button.NEXT)
            self.assertEqual(f.ref(there + button.PREVIOUS), here)
            here, seen = there, seen + 1
        self.assertGreater(seen, 10)

    def test_the_materials_are_in_the_menus_package(self):
        import online_mode
        archive = graphics_tab.Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / 'update2.pak')
        try:
            find = lambda name: archive.read(next(i for i in range(len(archive.names)) if archive.logical(i).lower() == name))
            _, rows = online_mode.package_rows(online_mode.Igz(find('packages/generated/ui/domains/juicedomain_startscreen_pkg.igz')))
            names = {n for n, _ in File(find('materialinstances/ui/levelselect_materials.igz')).roots()[2]}
        finally:
            archive.f.close()
        self.assertIn('materialinstances/ui/levelselect_materials.igz', {p for _, p in rows})
        self.assertLessEqual({button.ICON, button.PATTERN}, names)

    def test_twice_is_once(self):
        self.assertEqual(button.button(self.made), self.made)


if __name__ == '__main__':
    unittest.main()
