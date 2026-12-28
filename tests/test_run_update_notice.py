"""run.py's notice of a newer version: a published one asks GitHub, a numbered test build the address in its
UPDATES (only the packages made for testers have it). No network."""
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from paths import ROOT

sys.path.insert(0, str(ROOT))
import run  # noqa: E402

CHANNEL = 'https://tests.example/a/latest.json'


class UpdateNoticeTests(unittest.TestCase):
    def notice(self, version, tag):
        """(the address asked, what the game is told) for this version when the answer names tag."""
        env, asked = {}, []

        def answer(request, timeout):
            asked.append(request.full_url)
            return io.BytesIO(json.dumps({'tag_name': tag}).encode())
        with mock.patch('urllib.request.urlopen', answer), mock.patch.object(run, 'say', lambda line: None):
            run.update_notice(env, version)
        return asked, env.get('BB_UPDATE_AVAILABLE')

    def test_who_is_asked(self):
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(run, 'PORT', Path(folder)):
            self.assertEqual(self.notice('v0.9.11-test1-windows', 'v0.9.10'), ([run.RELEASES_API], None))
            (Path(folder) / 'bin').mkdir()
            (Path(folder) / 'bin/UPDATES').write_text(CHANNEL + '\n')
            self.assertEqual(self.notice('v0.9.11-test1-windows', 'v0.9.11-test2'), ([CHANNEL], 'v0.9.11-test2'))
            self.assertEqual(self.notice('v0.9.11-test2-windows', 'v0.9.11-test2'), ([CHANNEL], None))
            self.assertEqual(self.notice('v0.9.11-test10-windows', 'v0.9.11-test9'), ([CHANNEL], None))
            self.assertEqual(self.notice('v0.9.11-test10-windows', 'v0.9.11'), ([CHANNEL], 'v0.9.11'))
            for version in ('v0.9.11-windows', 'v0.9.11', 'v0.9.11-2-gabc1234-windows'):
                self.assertEqual(self.notice(version, 'v0.9.12'), ([run.RELEASES_API], 'v0.9.12'), version)
            (Path(folder) / 'bin/UPDATES').write_text('http://tests.example/a.json')
            self.assertEqual(self.notice('v0.9.11-test1-windows', 'v0.9.11')[0], [run.RELEASES_API])


if __name__ == '__main__':
    unittest.main()
