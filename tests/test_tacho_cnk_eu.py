import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))

import mod_format  # noqa: E402
import tacho_cnk  # noqa: E402


class TachoCnkEuTests(unittest.TestCase):
    def test_each_package_has_its_european_copy(self):
        for path in (tacho_cnk.CNK, tacho_cnk.LOADOUTS):
            with tempfile.TemporaryDirectory() as tmp:
                eu = tacho_cnk.eu_package(path, tmp)
                self.assertEqual(tacho_cnk.eu_package(path, tmp), eu)   # made once
                usa_manifest = mod_format.inspect_zip(path)[0]
                manifest = mod_format.inspect_zip(eu)[0]
                self.assertEqual(manifest['id'], usa_manifest['id'])
                with zipfile.ZipFile(eu) as z:
                    raw = json.loads(z.read('mod.json'))
                    ops = raw['operations'] + [o for s in raw.get('operationSets', {}).values() for o in s]
                    texts = {Path(o['asset']).stem.rsplit('_', 1)[-1] for o in ops
                             if o['kind'] == 'archive_asset' and o['asset'].endswith('.lng')}
                    self.assertFalse(texts & {'mx', 'pt'})          # the EU game's languages only
                    for name in z.namelist():
                        if name.endswith('.xml'):
                            self.assertIn(b'CUSA14876', z.read(name))
                            self.assertNotIn(b'CUSA13795</ID>', z.read(name))

    def test_the_edition_chooses_the_package(self):
        with tempfile.TemporaryDirectory() as tmp:
            game = Path(tmp) / 'game'
            (game / 'archives').mkdir(parents=True)
            (game / 'archives' / 'update2.pak').write_bytes(b'')
            mods = Path(tmp) / 'mods'
            env = {'BB_PROGRESS_DIR': tmp}
            usa = tacho_cnk.active(env, tmp, tacho_cnk.USA, mods, game)
            eu = tacho_cnk.active(env, tmp, tacho_cnk.EU, mods, game)
            self.assertEqual(usa, {tacho_cnk.CNK_ID: tacho_cnk.CNK, tacho_cnk.LOADOUTS_ID: tacho_cnk.LOADOUTS})
            self.assertEqual(set(eu), set(usa))
            self.assertTrue(all(p.parent == Path(tmp) / 'mod-state' / 'tacho-eu' for p in eu.values()))
            self.assertEqual(tacho_cnk.active(env, tmp, 'CUSA00000', mods, game), {})


if __name__ == '__main__':
    unittest.main()
