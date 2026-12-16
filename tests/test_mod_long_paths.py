"""The mod library's paths in Windows' extended-length form (mod_components.long_path): a package
in a deep folder (C:\\Users\\<name>\\Documents\\...) has files past 259 characters, which failed
with "[WinError 3]" on PCs without long paths enabled."""
from paths import ROOT
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(ROOT / 'scripts'))
from mod_components import long_path, plain_path  # noqa: E402


@unittest.skipUnless(os.name == 'nt', 'extended-length paths are a Windows form')
class LongPathTests(unittest.TestCase):
    def test_forms(self):
        self.assertEqual(str(long_path(Path('C:/CTR/mod-state'))), '\\\\?\\C:\\CTR\\mod-state')
        self.assertEqual(str(long_path(Path('\\\\nas\\games\\ctr'))), '\\\\?\\UNC\\nas\\games\\ctr')
        self.assertEqual(long_path(long_path(Path('C:/CTR'))), long_path(Path('C:/CTR')))
        self.assertEqual(plain_path(long_path(Path('C:/CTR/a'))), Path('C:/CTR/a'))
        self.assertEqual(plain_path(long_path(Path('\\\\nas\\games'))), Path('\\\\nas\\games'))
        self.assertEqual(plain_path(Path('C:/CTR')), Path('C:/CTR'))

    def test_files_past_the_limit(self):
        with tempfile.TemporaryDirectory() as temp:
            deep = long_path(Path(temp)) / ('d' * 120) / ('e' * 120) / 'payloads'
            deep.mkdir(parents=True)
            target = deep / 'textures' / ('GuiStandard_diffuse,textures@!ui!Octane!Boost!' + 'x' * 40 + '.igz')
            target.parent.mkdir()
            target.write_bytes(b'igz')
            self.assertGreater(len(str(plain_path(target))), 259)
            copy = deep / 'copy.igz'
            shutil.copy2(target, copy)
            self.assertEqual(copy.read_bytes(), b'igz')
            shutil.rmtree(long_path(Path(temp)) / ('d' * 120))

    def test_file_map_accepts_long_source(self):
        from mod_overlays import file_map
        from mod_file_paths import read_map
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            game = root / 'game'
            game.mkdir()
            source = long_path(root / ('a' * 120) / ('b' * 120) / 'cup.igz')
            source.parent.mkdir(parents=True)
            source.write_bytes(b'cup')
            mapping = root / 'cup-files.map'
            file_map(game, mapping, root / 'dirs', [(Path('ui/cup.igz'), source)])
            stamp = mapping.stat()
            _, files = read_map(str(mapping), str(game), stamp.st_mtime_ns, stamp.st_size)
            # Past 259 characters the engine is given the extended form, which Windows opens
            # without the system's long-path setting; a shorter one keeps the usual form.
            self.assertGreater(len(str(plain_path(source))), 259)
            self.assertEqual(files['ui/cup.igz'], long_path(plain_path(source)))
            short = root / 'short.igz'
            short.write_bytes(b'short')
            file_map(game, mapping, root / 'dirs', [(Path('ui/short.igz'), short)])
            stamp = mapping.stat()
            _, files = read_map(str(mapping), str(game), stamp.st_mtime_ns, stamp.st_size)
            self.assertEqual(files['ui/short.igz'], plain_path(long_path(short).resolve()))
            shutil.rmtree(long_path(root / ('a' * 120)))

    def test_overlays_prepared_past_the_limit(self):
        """A port in a deep folder (C:\\Users\\<name>\\Desktop\\...-windows\\...) with a mod file of a long name
        (sound_streams/wavs/Music/mus_...,music_bank,NoLoc,48000,40,0,1.snd) failed with [Errno 2] and left
        the port's own packages out of the launch."""
        import mod_content
        with tempfile.TemporaryDirectory() as temp:
            state = long_path(Path(temp)) / ('s' * 150) / 'mod-state'
            state.mkdir(parents=True)
            target = 'sound_streams/wavs/Music/mus_frontscreen_menu_lp_cnk,music_bank,NoLoc,48000,40,0,1.snd'
            cache = state / 'extensions/overlays' / ('0' * 24)
            self.assertGreater(len(str(plain_path(cache / 'files' / target))), 259)
            cache.parent.mkdir(parents=True)
            staging = Path(tempfile.mkdtemp(prefix='building-', dir=cache.parent))
            dest = mod_content.under(staging / 'files', target)
            dest.parent.mkdir(parents=True)
            dest.write_bytes(b'snd')
            mod_content.publish_profile(staging, cache, print)
            self.assertEqual((cache / 'files' / target).read_bytes(), b'snd')
            shutil.rmtree(long_path(Path(temp)) / ('s' * 150))


if __name__ == '__main__':
    unittest.main()
