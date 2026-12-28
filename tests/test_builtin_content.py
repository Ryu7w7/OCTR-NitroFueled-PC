import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))

import builtin_content  # noqa: E402
import components  # noqa: E402
import online_content  # noqa: E402
import tacho_cnk  # noqa: E402

USA, EU = 'CUSA13795', 'CUSA14876'


class BuiltinContentTests(unittest.TestCase):
    def setUp(self):
        builtin_content._ids.clear()

    def test_each_edition_has_a_pinned_package_on_both_systems(self):
        self.assertEqual(set(builtin_content.PACKAGES), {USA, EU})
        for table in (components.COMPONENTS, components.LINUX_COMPONENTS):
            for name in builtin_content.PACKAGES.values():
                path, size, sha = table[name][0]
                self.assertTrue(path.startswith('content/') and path.endswith('.zip'))
                self.assertGreater(size, 0)
                self.assertEqual(len(sha), 64)
        self.assertEqual(len(builtin_content.digests()), 2)

    def test_the_edition_package_is_used_once_downloaded_by_its_own_id(self):
        for title in (USA, EU):
            name = builtin_content.PACKAGES[title]
            with tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / components.COMPONENTS[name][0][0]
                path.parent.mkdir(parents=True)
                path.write_bytes(b'x')
                with mock.patch.object(builtin_content, 'root', return_value=Path(tmp)), \
                        mock.patch.object(builtin_content, 'package_id', return_value='own-content'), \
                        mock.patch.object(components, 'ensure', return_value=True) as ensure:
                    found = builtin_content.active({}, tmp, title, log=lambda s: None)
            self.assertEqual(found, {'own-content': path})
            self.assertEqual(ensure.call_args.args[:2], (name, Path(tmp)))

    def test_older_downloads_of_the_edition_are_deleted(self):
        name = builtin_content.PACKAGES[USA]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / components.COMPONENTS[name][0][0]
            path.parent.mkdir(parents=True)
            others = ['octr-content-eu-1.0.0.zip', 'octr-content-usa-mine.zip', 'notes.txt']
            for file in (path.name, 'octr-content-usa-1.0.0.zip', *others):
                (path.parent / file).write_bytes(b'x')
            with mock.patch.object(builtin_content, 'root', return_value=Path(tmp)), \
                    mock.patch.object(components, 'ensure', return_value=True):
                # a package that cannot be read: the older one is not touched
                with mock.patch.object(builtin_content, 'package_id', side_effect=ValueError), \
                        self.assertRaises(components.MissingComponent):
                    builtin_content.active({}, tmp, USA, log=lambda s: None)
                self.assertTrue((path.parent / 'octr-content-usa-1.0.0.zip').exists())
                with mock.patch.object(builtin_content, 'package_id', return_value='own-content'):
                    builtin_content.active({}, tmp, USA, log=lambda s: None)
            self.assertEqual({p.name for p in path.parent.iterdir()}, {path.name, *others})

    def test_another_edition_or_version_gets_nothing(self):
        with mock.patch.object(components, 'ensure') as ensure:
            self.assertEqual(builtin_content.active({}, '.', 'CUSA00000', log=lambda s: None), {})
        ensure.assert_not_called()

    def test_a_missing_download_stops_the_launch(self):
        for title in (USA, EU):
            with mock.patch.object(components, 'ensure', return_value=False):
                with self.assertRaises(components.MissingComponent) as caught:
                    builtin_content.active({}, '.', title, log=lambda s: None)
            self.assertEqual(caught.exception.args[0], builtin_content.PACKAGES[title])
            self.assertIn('OCTR no pudo descargar', components.missing_message(caught.exception))

    def test_it_can_be_turned_off(self):
        with mock.patch.object(components, 'ensure') as ensure:
            self.assertEqual(builtin_content.active({'BB_BUILTIN_CONTENT': '0'}, '.', USA, log=lambda s: None), {})
        ensure.assert_not_called()

    def test_windows_keeps_it_in_the_port_linux_in_the_data_folder(self):
        # Keep pathlib on the host platform while exercising both installation layouts.
        with mock.patch.object(builtin_content, 'os') as platform:
            platform.name = 'nt'
            self.assertEqual(builtin_content.root('/data'), components.ROOT)
            platform.name = 'posix'
            self.assertEqual(builtin_content.root('/data'), Path('/data'))

    def test_it_never_blocks_an_aspect_ratio(self):
        builtin_content._ids.update({'content-usa': 'own-content'})
        with mock.patch.object(builtin_content, 'root', return_value=Path('nowhere')):
            self.assertTrue(tacho_cnk.only_built_in({'BB_MOD_PACKAGES_USED': 'own-content'}))
            self.assertTrue(tacho_cnk.only_built_in({'BB_MOD_PACKAGES_USED': f'own-content,{tacho_cnk.CNK_ID}'}))
            self.assertFalse(tacho_cnk.only_built_in({'BB_MOD_PACKAGES_USED': 'own-content,someone-else'}))

    def test_the_online_check_knows_the_pinned_package_by_its_folder(self):
        pinned = next(iter(builtin_content.digests()))
        folder = Path('data', 'mod-state', 'packages', pinned, 'own-content')
        self.assertEqual(online_content.own_package(folder / 'assets' / 'abc'), folder)
        self.assertIsNone(online_content.own_package(Path('data', 'mod-state', 'packages', '0' * 64, 'x', 'y')))

    def test_calum_s_packages_are_allowed_online_as_released(self):
        import xml.etree.ElementTree as ET
        import zipfile
        with tempfile.TemporaryDirectory() as tmp:
            for package in (tacho_cnk.CNK, tacho_cnk.LOADOUTS):
                for name, path in (('usa', package), ('eu', tacho_cnk.eu_package(package, tmp))):
                    folder = Path(tmp, name, package.stem)
                    with zipfile.ZipFile(path) as z:
                        z.extractall(folder)
                    inside = next(p for p in folder.glob('assets*/**/*') if p.is_file())
                    self.assertEqual(online_content.own_package(inside), folder)
                    for xml in (folder / 'patches').glob('*.xml'):
                        for meta in ET.parse(xml).getroot().iter('Metadata'):
                            self.assertIn(online_content.patch_digest(meta), online_content.APPROVED_MOD_PATCHES)
                    online_content._manifests.clear()
                    inside.write_bytes(inside.read_bytes() + b'x')
                    self.assertIsNone(online_content.own_package(inside))

    def test_its_entries_count_as_the_game_s_own(self):
        game = online_content.GameIndex('nowhere')
        game.add_own('looseData/systemData.igz', b'own registration')
        game.add_own('behaviors/Karts/KartX/SharedKart_Behavior.hkb', b'kart')
        self.assertTrue(game.has('behaviors/karts/kartx/sharedkart_behavior.hkb'))
        self.assertEqual(online_content.entry_reasons('behaviors/Karts/KartX/SharedKart_Behavior.hkb', b'kart', game), [])
        self.assertEqual(game.system_data(), b'own registration')
        self.assertNotEqual(online_content.entry_reasons('behaviors/Karts/KartX/SharedKart_Behavior.hkb', b'other', game), [])


if __name__ == '__main__':
    unittest.main()
