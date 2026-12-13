"""Miku's own invincibility mask (tools/miku_mask.py) and the extra country flags (tools/extra_flags.py); the game file
checks need BB_TEST_GAME."""
from paths import ROOT
import os
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(ROOT / 'tools'))
try:
    import miku_emblem  # noqa: E402
except ImportError as error:                # Pillow, which only the packer needs
    raise unittest.SkipTest(str(error))
import extra_flags  # noqa: E402
import miku_look  # noqa: E402
import miku_mask  # noqa: E402
import pit_stop  # noqa: E402
from archive_reader import Archive  # noqa: E402
from racer_registry import File  # noqa: E402


class HashTests(unittest.TestCase):
    def test_integer_key_hash(self):
        self.assertEqual(miku_mask.int_hash(7), 0xBDFAF04C)     # as the game's code has it (0xfe83c0)
        self.assertEqual(miku_mask.int_hash(2), 0xFF4D1170)     # 0xfb1670

    def test_blue_band_becomes_red(self):
        blue, white, red, line, clear = (0, 100, 205, 255), (240, 240, 240, 255), (255, 22, 22, 255), (0, 0, 0, 255), (0, 0, 0, 0)
        half = (120, 170, 222, 255)                              # the band's edge: half blue, half white
        out = extra_flags.blue_to_red(b''.join(map(bytes, (blue, white, red, line, clear, half))))
        got = [tuple(out[i:i + 4]) for i in range(0, len(out), 4)]
        self.assertEqual(got[:5], [red, white, red, line, clear])
        self.assertTrue(all(abs(a - b) <= 2 for a, b in zip(got[5], (248, 131, 131, 255))), got[5])


class EmblemTests(unittest.TestCase):
    def test_the_mesh_fits_and_faces_out(self):
        vertices, faces = miku_emblem.mesh()
        self.assertLessEqual(len(vertices), 1258)
        self.assertLessEqual(3 * len(faces), 3930)
        for face in faces:
            a, b, c = (vertices[i][0] for i in face)
            u, v = [b[k] - a[k] for k in range(3)], [c[k] - a[k] for k in range(3)]
            out = u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]
            self.assertGreater(sum(x * sum(vertices[i][1][k] for i in face) for k, x in enumerate(out)), 0)
        self.assertTrue(all(0 <= t <= 1 for v in vertices for t in v[2]))

    def test_new_names_are_as_long(self):
        for old, new in miku_look.RENAMED:
            self.assertEqual(len(old), len(new))


@unittest.skipUnless(os.environ.get('BB_TEST_GAME'), 'needs the game (BB_TEST_GAME)')
class GameFileTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = {}
        wanted = {p.lower() for p in (miku_mask.MASK_SCRIPT, *miku_mask.EFFECT_SCRIPTS, miku_mask.ICON_SCRIPT,
                                      *miku_mask.SCRIPTS, *miku_mask.BANKS.values(), miku_look.PACKAGE,
                                      extra_flags.PACKAGE, extra_flags.TEXTURE.format('France'),
                                      'looseData/systemData.igz')}
        for pak in ('update.pak', 'update2.pak'):
            archive = Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / pak)
            for entry in archive.files:
                path = entry['path'].replace('\\', '/').lower()
                if path in wanted:
                    cls.files[path] = bytes(archive.extract(entry))

    def get(self, path):
        return self.files[path.lower()]

    def test_every_other_mask_keeps_its_branch(self):
        own = {miku_mask.MASK_SCRIPT: miku_mask.mask_script, miku_mask.ICON_SCRIPT: miku_mask.icon_script,
               **{p: miku_mask.look_script for p in miku_mask.EFFECT_SCRIPTS}}
        for path in (*miku_mask.SCRIPTS, *own):
            old = File(self.get(path))
            make = own.get(path, miku_mask.as_aku_aku)
            new = File(make(self.get(path)))
            before = [miku_mask.cases(old, t) for _s, t in miku_mask.switches(old)]
            after = [miku_mask.cases(new, t) for _s, t in miku_mask.switches(new)]
            for a, b in zip(before, after):
                self.assertEqual({k: v for k, v in b.items() if k != miku_mask.MIKU}, a, path)
                self.assertIn(miku_mask.MIKU, b, path)
            # nothing of the game's own objects moved or changed but the tables and the counts of references
            self.assertEqual(len(old.objects()), sum(1 for o, _t in new.objects() if o < len(old.data)), path)

    def test_the_song_is_only_in_mikus_branch(self):
        f = File(miku_mask.mask_script(self.get(miku_mask.MASK_SCRIPT)))
        start = next(c for c in (miku_mask.cases(f, t) for _s, t in miku_mask.switches(f)) if miku_mask.APO_APO in c)

        # the sounds by the hashes that the new bank's list of names has
        bank = File(miku_mask.bank(*(self.get(miku_mask.BANKS[b]) for b in (miku_mask.SOUND_BANK, miku_mask.MUSIC_BANK))))
        at = bank.ref(bank.roots()[1] + 0x20)
        names = {(bank.u32(at + 16 * i + 8), miku_mask.fnv1a(miku_mask.SOUND_BANK)): n
                 for i, (n, _o) in enumerate(bank.roots()[2])}

        def sounds(node):
            seen, todo, found = set(), [node], set()
            while todo:
                at = todo.pop()
                if at in seen:
                    continue
                seen.add(at)
                size = f.size(at) if at in f.typed else 8 * 8
                for tag, s in f.sites_in(at, size):
                    if tag == 'ROFS':
                        todo.append(f.ref(s))
                    elif tag == 'RHND':
                        value = f.u32(s)
                        found.add(f.handle(value)[0] if value >> 31 else names.get(miku_mask.linked(f)[value], ''))
            return {n for n in found if 'iku' in n and ('usic' in n or 'mus_' in n or 'Loop' in n)}
        mine = sounds(start[miku_mask.MIKU][1])
        self.assertEqual(mine, {miku_mask.mine(n) for n in miku_mask.OWN_MUSIC.values()} |
                         {miku_mask.mine(n) + '_component_data' for _d, n in miku_mask.OTHERS_MUSIC.values()})

    def test_her_files_have_the_hashes_of_their_names(self):
        """the game finds an effect by the hash beside its name: with the old one nothing was shown"""
        archive = Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / 'permanent.pak')
        entries = {e['path'].replace('\\', '/').lower(): e for e in archive.files}
        paths = [miku_look.EFFECT.format(e) for e in miku_look.EFFECTS] + [miku_look.MODEL, miku_look.MATERIAL]
        for path in paths:
            old = bytes(archive.extract(entries[path.lower()]))
            new = miku_look.renamed_file(old)
            self.assertEqual(len(new), len(old))
            changed = {a for a, b in miku_look.renamed_hashes(old).items() if a != b}
            words = {w for (w,) in struct.iter_unpack('<I', new[:len(new) & ~3])}
            self.assertFalse(changed & words, path)
            if path.startswith('vfx/'):
                f = File(new)
                at = f.ref(f.roots()[1] + 0x20)
                for i, (name, _o) in enumerate(f.roots()[2]):
                    self.assertEqual(f.u32(at + 16 * i + 8), miku_mask.fnv1a(name), path)
                self.assertIn(miku_look.mine(path).rsplit('/', 1)[1][:-4], [n for n, _o in f.roots()[2]])

    def test_her_trail_is_light_blue_and_her_own(self):
        archive = Archive(Path(os.environ['BB_TEST_GAME']) / 'archives' / 'permanent.pak')
        entries = {e['path'].replace('\\', '/').lower(): e for e in archive.files}
        old = bytes(archive.extract(entries[miku_look.TRAILS[0].lower()]))
        star = bytes(archive.extract(entries[f'textures/{miku_look.STAR}.igz'.lower()]))
        new = miku_look.with_stars(old, star)
        self.assertEqual(len(new), len(old))
        _w, _h, before = pit_stop.decode(old)
        w, _h, after = pit_stop.decode(new)
        seen = [after[i:i + 3] for i in range(0, len(after), 4) if after[i + 3] > 100]
        self.assertTrue(seen and all(b + 8 >= g >= r - 8 for r, g, b in seen))   # blues and white, no rainbow
        x, y, _side = miku_look.TRAIL_STARS[2]
        at = 4 * (y * w + x)
        self.assertGreater(after[at + 3], before[at + 3])                  # a star where it was put
        self.assertGreater(min(after[at:at + 3]), 200)
        sub_a = File(miku_look.effect(bytes(archive.extract(entries[miku_look.EFFECT.format('_sub_a').lower()])), False))
        trails = [d for d in sub_a.depends if 'bolted_trail' in d]
        glints = File(miku_look.starry(miku_look.effect(bytes(archive.extract(
            entries[miku_look.EFFECT.format('_sub_c').lower()])), False)))
        self.assertIn(f'textures:/{miku_look.STAR}.igz', glints.depends)
        self.assertNotIn(f'textures:/{miku_look.GLINT}.igz', glints.depends)
        self.assertIn(f'textures/{miku_look.STAR}.igz'.lower(), {e.lower() for e in entries})   # the game has it
        self.assertTrue(trails and all('fxt_miku_bolted_trail' in d for d in trails))

    def test_the_games_list_of_files_only_grows(self):
        def listed(data):
            f = File(data)
            info = f.find('igStreamingChunkInfo')
            at = f.ref(info + 0x38)
            return [(f.strings[f.u64(at + 16 * i)], f.strings[f.u64(at + 16 * i + 8)]) for i in range(f.u64(info + 0x28))]
        sample = miku_mask.mine(miku_mask.SAMPLE.format('mus_cmn_race_apoapo_invincibility_lp', miku_mask.SOUND_BANK))
        new = [miku_look.mine(miku_look.MODEL), sample, miku_look.mine(miku_look.COLOUR)]
        old, grown = listed(self.get(miku_look.PACKAGE)), listed(miku_look.package(self.get(miku_look.PACKAGE), new))
        bank = miku_mask.BANKS[miku_mask.SOUND_BANK].lower()
        at = next(i for i, (_k, p) in enumerate(old) if p == bank)
        # the sample just before its bank (the bank links the samples loaded before it), the rest at the end
        self.assertEqual(grown, old[:at] + [('sound_sample', sample.lower())] + old[at:] +
                         [('model', new[0].lower()), ('texture', new[2].lower())])

    def test_the_bank_keeps_the_games_sounds(self):
        data, music = (self.get(miku_mask.BANKS[b]) for b in (miku_mask.SOUND_BANK, miku_mask.MUSIC_BANK))
        old, new = File(data), File(miku_mask.bank(data, music))
        a, b = old.items(old.find('CSoundList')), new.items(new.find('CSoundList'))
        self.assertEqual(b[:len(a)], a)
        self.assertEqual([new.string_at(o + 0x30) for o in a], [old.string_at(o + 0x30) for o in a])
        self.assertEqual([new.string_at(o + 0x30) for o in b[len(a):]],
                         [miku_mask.mine(n) for k in (miku_mask.MUSIC_BANK, miku_mask.SOUND_BANK) for n in miku_mask.SOUNDS[k]])

    def test_no_file_of_the_ports_own_packages_is_edited_twice(self):
        """two packages that edit one entry are not launched together: the port's content would be left out"""
        import json
        import zipfile
        edited = {p.lower() for p in (miku_mask.MASK_SCRIPT, *miku_mask.EFFECT_SCRIPTS, miku_mask.ICON_SCRIPT,
                                      *miku_mask.SCRIPTS, miku_mask.HUB_SCRIPT, miku_mask.BANKS[miku_mask.SOUND_BANK],
                                      miku_look.PACKAGE, miku_look.ICONS, extra_flags.PACKAGE, extra_flags.ICONS)}
        for package in (ROOT / 'scripts' / 'tacho_cnk').glob('*.zip'):
            with zipfile.ZipFile(package) as z:
                text = json.loads(z.read(next(n for n in z.namelist() if n.endswith('mod.json'))))
            todo, theirs = [text], set()
            while todo:
                at = todo.pop()
                if isinstance(at, dict):
                    theirs.add(str(at.get('asset', '')).lower())
                    todo += at.values()
                elif isinstance(at, list):
                    todo += at
            self.assertFalse(edited & theirs, package.name)

    def test_peru_goes_after_the_games_stickers(self):
        blob = self.get('looseData/systemData.igz')
        old, new = File(blob), File(extra_flags.sticker(blob, 'Peru', 'France'))
        lists = [f.items(extra_flags.one(f, extra_flags.STICKERS, 'CKartCustomizationStickerList')) for f in (old, new)]
        self.assertEqual(lists[1][:-1], lists[0])
        peru = lists[1][-1]
        self.assertEqual(new.string_at(peru + 0x10), 'Peru')
        self.assertEqual(new.handle(new.u32(peru + 0x70)), ('Sticker_Flag_Peru', 'Sticker_Flag_Gp01_Peru_materials'))
        self.assertEqual(new.ref(peru + 0x80), new.ref(extra_flags.one(new, 'Sticker_Flag_France') + 0x80))

    def test_the_flag_is_red_white_and_red(self):
        made = extra_flags.recoloured(self.get(extra_flags.TEXTURE.format('France')))
        w, h, rgba = pit_stop.decode(made)
        row = [rgba[(h // 2 * w + x) * 4:][:4] for x in (w // 4, w // 2, 3 * w // 4)]
        for p in (row[0], row[2]):
            self.assertTrue(p[0] > 230 and p[1] < 50 and p[2] < 50, tuple(p))
        self.assertTrue(min(row[1][:3]) > 220, tuple(row[1]))


if __name__ == '__main__':
    unittest.main()
