"""Generated online menus and external mod files can share the same guest path."""
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import online_content as oc  # noqa: E402
from mod_components import long_path, plain_path  # noqa: E402
from mod_overlays import file_map  # noqa: E402


class OnlineContentPathTests(unittest.TestCase):
    def check_menu(self, extended):
        guest = Path('vsc/ui/octane_lobby_privategamesettings/'
                     'octane_lobby_privategamesettings_levelselectbutton.igz')
        # Keep cleanup extended too, even on Windows without long paths enabled.
        with tempfile.TemporaryDirectory(dir=long_path(tempfile.gettempdir())) as temp:
            root = plain_path(Path(temp).resolve())
            game = root / 'game'
            game.mkdir()
            out = root / 'out'
            mapping = out / 'online-mode' / 'cup-files.map'
            mapping.parent.mkdir(parents=True)
            # Force the real map writer across MAX_PATH even with a short temp root.
            asset = Path('d' * 130) / guest if extended else Path('menu.igz')
            for folder in (out, root / 'out-neighbor'):
                with self.subTest(folder=folder.name):
                    source = long_path(folder / 'online-mode' / 'permanent-ui-assets' / asset)
                    source.parent.mkdir(parents=True)
                    source.write_bytes(b'menu script')
                    file_map(game, mapping, root / 'dirs', [(guest, source)])
                    [(relative, host)] = oc.read_file_map(mapping)
                    self.assertEqual(relative, guest.as_posix())
                    self.assertEqual(host.startswith('\\\\?\\'), extended)
                    reasons, looked = oc.mod_reasons(game, game, mapping, None, out)
                    sources = oc.mod_sources(mapping, None, out)
                    if folder == out:
                        self.assertEqual((reasons, looked, sources), ([], 0, []))
                    else:
                        self.assertEqual(looked, 1)
                        self.assertTrue(any(relative in reason for reason in reasons), reasons)
                        self.assertEqual(sources, [host])

    def test_ordinary_paths(self):
        self.check_menu(extended=False)

    @unittest.skipUnless(os.name == 'nt', 'Windows extended-length paths')
    def test_extended_source_with_ordinary_output_folder(self):
        self.check_menu(extended=True)


if __name__ == '__main__':
    unittest.main()
