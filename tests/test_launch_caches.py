"""What a launch keeps from the one before (the mods' digests, the online class): used again, and read again on a change."""
from paths import ROOT  # noqa: F401  (scripts/ in the path)
import json
import os
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import mod_components
import online_content


class DigestTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name)
        self.file, self.store = self.folder / 'mod.zip', self.folder / 'digests.json'
        self.file.write_bytes(b'one')
        os.utime(self.file, ns=(10 ** 18, 10 ** 18))
        for name, value in (('_digests', {}), ('_digest_store', None), ('_digests_saved', None)):
            patch = mock.patch.object(mod_components, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def forget(self):
        mod_components._digests.clear()
        mod_components._digest_store = None

    def test_kept_between_launches(self):
        mod_components.kept_digests(self.store)
        digest = mod_components.kept_sha(self.file)
        self.assertEqual(digest, mod_components.sha(self.file))
        mod_components.save_digests()
        self.forget()
        mod_components.kept_digests(self.store)
        with mock.patch.object(mod_components, 'sha', side_effect=AssertionError('read again')):
            self.assertEqual(mod_components.kept_sha(self.file), digest)

    def test_a_changed_file_is_read_again(self):
        mod_components.kept_digests(self.store)
        first = mod_components.kept_sha(self.file)
        self.file.write_bytes(b'two')      # the same size, another time
        self.assertNotEqual(mod_components.kept_sha(self.file), first)

    def test_fresh_and_gone_files_and_a_broken_store(self):
        self.store.write_text('not json')
        mod_components.kept_digests(self.store)
        fresh, gone = self.folder / 'fresh.pak', self.folder / 'gone.pak'
        fresh.write_bytes(b'x')
        gone.write_bytes(b'y')
        os.utime(gone, ns=(10 ** 18, 10 ** 18))
        for path in (self.file, fresh, gone):
            mod_components.kept_sha(path)
        gone.unlink()
        mod_components.save_digests()
        self.assertEqual([Path(p).name for p in json.loads(self.store.read_text())], ['mod.zip'])


class OnlineClassTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.out = Path(temporary.name) / 'out'
        self.mods = Path(temporary.name) / 'mods'
        self.mods.mkdir()
        (self.out / 'online-mode').mkdir(parents=True)
        self.mod, self.own = self.mods / 'new.pak', self.out / 'online-mode' / 'menu.igz'
        self.mod.write_bytes(b'mod')
        os.utime(self.mod, ns=(10 ** 18, 10 ** 18))

    def launch(self):
        """the files a launch writes again, always the same"""
        self.own.write_bytes(os.urandom(8))
        rows = [(b'archives/new.pak', str(self.mod).encode()), (b'ui/menu.igz', str(self.own).encode())]
        self.map = self.out / 'cup-files.map'
        self.map.write_bytes(b'BBFILE01' + struct.pack('<I', len(rows)) +
                             b''.join(struct.pack('<II', len(a), len(b)) + a + b for a, b in rows))
        (self.out / 'patches-applied.json').write_text('[]')

    def classify(self):
        with mock.patch.object(online_content, 'mod_reasons', return_value=([], 1)) as reasons:
            result = online_content.classify(self.mods, None, self.out, self.map)
        self.assertEqual(result, ('characters', []))
        return reasons.called

    def test_used_again_until_a_mod_changes(self):
        self.launch()
        self.assertTrue(self.classify())
        self.launch()
        self.assertFalse(self.classify())
        self.mod.write_bytes(b'MOD')
        self.assertTrue(self.classify())


if __name__ == '__main__':
    unittest.main()
