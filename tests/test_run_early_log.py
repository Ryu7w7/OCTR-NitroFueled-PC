"""run.py's log when a launch stops before the game: the player always has a file to send. No game, no network."""
import contextlib
import io
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from paths import ROOT

import sys
sys.path.insert(0, str(ROOT))
import run  # noqa: E402


class EarlyLogTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.data = Path(temp.name)
        env = {'BB_DATA_DIR': str(self.data)}
        for patch in (mock.patch.dict(os.environ, env), mock.patch.object(run, 'LOG', None),
                      mock.patch.object(run, 'EARLY', None), mock.patch.object(run, 'CONSOLE', io.StringIO())):
            patch.start()
            self.addCleanup(patch.stop)
        for name in ('BB_USER_NAME', 'BB_ONLINE_NAME', 'BB_SAVE_LOG'):
            os.environ.pop(name, None)

    def stops(self, call, *args):
        with self.assertRaises(SystemExit) as stopped, contextlib.redirect_stderr(io.StringIO()):
            call(*args)
        return stopped.exception.code

    def test_the_lines_before_the_log_and_the_reason(self):
        run.EARLY = []
        run.say('Nickname Ryu: registered')
        self.assertEqual(self.stops(run.fail, 'The tracks could not be downloaded.'), 1)
        log = (self.data / 'last_run.log').read_text(encoding='utf-8')
        self.assertTrue(log.startswith('--- SacredFire launch '))
        self.assertTrue(log.endswith('Nickname Ryu: registered\nThe tracks could not be downloaded.\n'))
        os.environ['BB_USER_NAME'] = 'Ryu'
        self.stops(run.fail, 'Again.')
        self.assertIn('Again.', (self.data / 'last_run_Ryu.log').read_text(encoding='utf-8'))

    def test_another_games_log_is_not_touched(self):
        (self.data / 'last_run.log').write_text('the open game\n', encoding='utf-8')
        self.stops(run.fail, 'SacredFire is already running from this folder')
        self.assertEqual((self.data / 'last_run.log').read_text(encoding='utf-8'), 'the open game\n')

    def test_a_launch_without_its_tracks_leaves_a_log(self):
        def sync(config, log):
            log('Content: 3 files to download')
            raise run.track_content.RequiredContent('no answer')
        with mock.patch.object(run, 'remove_obsolete_files'), mock.patch.object(run, 'setup_online'), \
                mock.patch.object(run, 'check_folder'), mock.patch.object(run.track_content, 'sync', sync), \
                mock.patch.dict(os.environ, {'BB_CONFIG': str(self.data / 'bbport.ini')}):
            self.assertEqual(self.stops(run.launch, []), 1)
        log = (self.data / 'last_run.log').read_text(encoding='utf-8')
        self.assertIn('Content: 3 files to download\n', log)
        self.assertIn('no answer', log)

    def test_no_log_where_the_folder_cannot_be_written(self):
        run.EARLY = []
        os.environ['BB_DATA_DIR'] = str(self.data / 'missing')
        self.assertEqual(self.stops(run.fail, 'Stopped.', 2), 2)


if __name__ == '__main__':
    unittest.main()
