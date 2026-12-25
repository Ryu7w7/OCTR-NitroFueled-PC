# SPDX-License-Identifier: GPL-2.0-or-later
"""run.sh's launch: what the Windows one (run.py) does around the game, done here too."""
import contextlib
import io
import os
import signal
import subprocess
import sys
import tempfile
import time
import types
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))

# In place of Python: notes each step and answers the ones the launch cannot go without.
PYTHON = '''#!{python}
import os, sys
from pathlib import Path
name = sys.argv[1]
if name == '-u':
    name = sys.argv[2]
with open(os.environ['STEPS'], 'a') as f:
    f.write(' '.join(a for a in sys.argv[1:] if a != '-u').replace(os.environ['BB_DATA_DIR'], 'DATA') + '\\n')
if name in ('scripts/launch_lock.py', 'scripts/perf_report.py'):
    os.execv(sys.executable, [sys.executable, *sys.argv[1:]])   # the launch's lock is inherited
if name == 'scripts/online_config.py' and os.environ.get('TEST_ONLINE'):
    Path(sys.argv[sys.argv.index('--env-file') + 1]).write_bytes(b'BB_ONLINE=1\\0')
if name == 'scripts/mods.py':
    print(sys.argv[2])
if name == 'scripts/boot_cache.py':
    print('boot')
'''
PROBE = '''#!{python}
import os, sys, time
from pathlib import Path
if '--cpu-features' in sys.argv:
    sys.exit(0)
tries = Path(os.environ['BB_DATA_DIR'], 'tries')
n = len(tries.read_text()) if tries.exists() else 0
tries.write_text('x' * (n + 1))
print('game line', n, flush=True)
if os.environ.get('TEST_SLEEP'):
    time.sleep(30)
codes = os.environ['CODES'].split(',')
sys.exit(int(codes[min(n, len(codes) - 1)]))
'''


class OnlineSettingsTests(unittest.TestCase):
    def test_what_the_online_setup_sets_reaches_the_game(self):
        # run.sh gets run.py's setup_online through scripts/online_config.py, which passes on only the names it knows
        import ast
        source = (ROOT / 'run.py').read_text(encoding='utf-8')
        setup = next(n for n in ast.parse(source).body if isinstance(n, ast.FunctionDef) and n.name == 'setup_online')
        names = {n.targets[0].slice.value for n in ast.walk(setup)
                 if isinstance(n, ast.Assign) and isinstance(n.targets[0], ast.Subscript)
                 and getattr(n.targets[0].value, 'id', '') == 'env' and isinstance(n.targets[0].slice, ast.Constant)}
        self.assertIn('BB_ONLINE_SERVER', names)
        config = ast.parse((ROOT / 'scripts/online_config.py').read_text(encoding='utf-8'))
        passed = next(ast.literal_eval(n.value) for n in config.body
                      if isinstance(n, ast.Assign) and n.targets[0].id == 'EXPORT_KEYS')
        self.assertEqual(names - set(passed), set())


@unittest.skipIf(os.name == 'nt', 'the Linux launch')
class RunTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.data = Path(temporary.name).resolve()
        game = self.data / 'game'
        game.mkdir()
        (game / 'eboot.bin').write_bytes(b'x')
        for name, text in (('python', PYTHON), ('probe', PROBE)):
            path = self.data / name
            path.write_text(text.replace('{python}', sys.executable))
            path.chmod(0o755)
        self.env = {k: v for k, v in os.environ.items() if not k.startswith('BB_')}
        self.env.update(BB_PREBUILT='1', BB_PROBE=str(self.data / 'probe'), PYTHON=str(self.data / 'python'),
                        BB_DATA_DIR=str(self.data), BB_GAME_DIR=str(game), STEPS=str(self.data / 'steps'))

    def run_sh(self, codes, **env):
        return subprocess.run(['bash', 'run.sh'], cwd=ROOT, env={**self.env, 'CODES': codes, **env},
                              capture_output=True, text=True, timeout=60)

    def steps(self):
        return (self.data / 'steps').read_text().splitlines()

    def step(self, start):
        return next(i for i, line in enumerate(self.steps()) if line.startswith(start))

    def test_a_fault_while_starting_is_tried_again(self):
        result = self.run_sh('139,139,0')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((self.data / 'tries').read_text(), 'xxx')
        for n in range(3):
            self.assertIn(f'game line {n}', result.stdout)
        self.assertEqual(sum('perf_report.py --finish' in s for s in self.steps()), 3)
        self.assertEqual([p.name for p in (self.data / 'out').glob('perf-state*')], [])

    def test_it_stops_trying(self):
        result = self.run_sh('139')
        self.assertEqual(result.returncode, 139)
        self.assertEqual((self.data / 'tries').read_text(), 'xxx')
        self.assertIn('the game ended with code 139', result.stdout)

    def test_other_codes_are_not_tried_again(self):
        self.assertEqual(self.run_sh('7').returncode, 7)
        self.assertEqual((self.data / 'tries').read_text(), 'x')

    def test_without_the_report(self):
        result = self.run_sh('7', BB_PERF_LOG='0')
        self.assertEqual(result.returncode, 7)
        self.assertIn('game line 0', result.stdout)
        self.assertFalse(any('perf_report' in s for s in self.steps()))

    def test_restart_from_the_menu_goes_through_the_supervisor(self):
        result = self.run_sh('75,0', TEST_ONLINE='1')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((self.data / 'tries').read_text(), 'xx')
        self.assertEqual(sum(s.startswith('scripts/cloud_launch.py after') for s in self.steps()), 1)

    def test_order_of_the_steps(self):
        """As run.py: the tracks before the mods (which look at them), the account around the game."""
        self.run_sh('0', TEST_ONLINE='1')
        self.assertLess(self.step('scripts/track_content.py --sync'), self.step('scripts/mod_launch.py prepare'))
        self.assertLess(self.step('scripts/cloud_launch.py before'), self.step('scripts/perf_report.py --tee'))
        self.assertLess(self.step('scripts/perf_report.py --finish'), self.step('scripts/cloud_launch.py after'))
        self.assertIn('--progress DATA/user', self.steps()[self.step('scripts/cloud_launch.py after')])

    def test_offline_asks_the_server_nothing(self):
        self.run_sh('0')
        self.assertFalse(any('cloud_launch' in s for s in self.steps()))

    def test_stopping_the_launch_stops_the_game(self):
        with subprocess.Popen(['bash', 'run.sh'], cwd=ROOT, env={**self.env, 'CODES': '0', 'TEST_SLEEP': '1'},
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) as process:
            for line in process.stdout:
                if line.startswith('game line'):
                    break
            started = time.monotonic()
            process.send_signal(signal.SIGTERM)
            process.communicate(timeout=20)
            self.assertLess(time.monotonic() - started, 10)
            self.assertNotEqual(process.returncode, 0)
        self.assertEqual((self.data / 'tries').read_text(), 'x')
        self.assertEqual(subprocess.run(['pgrep', '-f', str(self.data / 'probe')], capture_output=True).stdout, b'')


class StepTests(unittest.TestCase):
    def test_overlays_prints_only_the_list(self):
        """run.sh reads this output as BB_ARCHIVE_PATCHES: a message in it broke the list's first patch."""
        import mod_launch
        import mod_overlays

        def for_launch(*_arguments):
            print('OCTR mods: update_hub2.pak is not in this game')
            return {'update.pak': Path('a.bbpatch'), 'update2.pak': Path('b.bbpatch')}
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(mod_overlays, 'for_launch', for_launch), \
                mock.patch.dict(os.environ, {'BB_ARCHIVE_PATCHES': '', 'BB_MOD_ARCHIVE_PLAN': 'plan'}), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            mod_launch.overlays(types.SimpleNamespace(game='game', out='out'))
        self.assertEqual(out.getvalue(), 'a.bbpatch|b.bbpatch\n')
        self.assertIn('update_hub2.pak', err.getvalue())

    def test_cloud_launch(self):
        import cloud_launch
        import run
        with tempfile.TemporaryDirectory() as folder:
            ini = Path(folder) / 'bbport.ini'
            for text, expected in (('online=1\n', [True]), ('cloud_sync=0\n', [])):
                ini.write_text(text)
                calls = []
                with mock.patch.dict(os.environ, {'BB_ONLINE': '1', 'BB_ONLINE_KEYHASH': 'k', 'BB_ONLINE_SERVER': 'host'}), \
                        mock.patch.object(run, 'server_settings', lambda *_a: {}), \
                        mock.patch.object(run, 'cloud_sync_game', lambda _e, _c, _p, _t, after: calls.append(after)):
                    self.assertEqual(cloud_launch.main(['after', '--config', str(ini), '--progress', folder,
                                                        '--title', 'CUSA13795']), 0)
                self.assertEqual(calls, expected)


if __name__ == '__main__':
    unittest.main()
