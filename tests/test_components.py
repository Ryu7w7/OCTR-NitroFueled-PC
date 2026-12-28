"""scripts/components.py: a part comes from the server's copy when the mirror cannot send it."""
from paths import ROOT  # noqa: F401  (scripts/ in the path)
import hashlib
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import components

DATA = b'the content'
PART = {'test': [('content/packs/test-1.0.zip', len(DATA), hashlib.sha256(DATA).hexdigest())]}


class MirrorTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        for patch in (mock.patch.dict(components.COMPONENTS, PART), mock.patch.dict(os.environ, {}, clear=False)):
            patch.start()
            self.addCleanup(patch.stop)
        os.environ.pop('BB_COMPONENTS_URL', None)
        self.asked = []

    def fake(self, working):
        def download(url, target, size, sha, log, title, version=None):
            self.asked.append(url)
            if not url.startswith(working):
                raise OSError('unreachable')
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(DATA)
        return download

    def test_the_server_when_the_mirror_fails(self):
        with mock.patch.object(components, 'download', self.fake(components.FALLBACK)):
            self.assertTrue(components.ensure('test', self.root, log=lambda _s: None))
        sha = PART['test'][0][2]
        self.assertEqual(self.asked, [f'{components.MIRROR}{sha}/test-1.0.zip'] * 2 +
                         [f'{components.FALLBACK}{sha}/test-1.0.zip'])
        self.assertEqual((self.root / PART['test'][0][0]).read_bytes(), DATA)

    def test_the_mirror_first(self):
        with mock.patch.object(components, 'download', self.fake(components.MIRROR)):
            self.assertTrue(components.ensure('test', self.root, log=lambda _s: None))
        self.assertEqual(len(self.asked), 1)

    def test_the_launchers_bar_goes_after(self):
        # "@progress update done" after a download, else the launcher kept a full bar with the game open
        for working, ok in ((components.MIRROR, True), ('nowhere', False)):
            lines = []
            (self.root / PART['test'][0][0]).unlink(missing_ok=True)
            with mock.patch.object(components, 'download', self.fake(working)):
                self.assertEqual(components.ensure('test', self.root, log=lines.append), ok)
            self.assertIn('@progress update done', lines)

    def test_neither(self):
        with mock.patch.object(components, 'download', self.fake('nowhere')):
            self.assertFalse(components.ensure('test', self.root, log=lambda _s: None))
            with self.assertRaises(components.MissingComponent):
                components.require('test', self.root, log=lambda _s: None)

    def test_a_chosen_url_only(self):
        os.environ['BB_COMPONENTS_URL'] = 'https://example.invalid/c'
        self.assertEqual(components.mirrors(), ['https://example.invalid/c/'])


if __name__ == '__main__':
    unittest.main()
