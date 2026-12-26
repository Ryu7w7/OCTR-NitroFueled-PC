"""1.0.0's portable folder (scripts/data_folder.py): the program in app\\, the player's in data\\, a folder unzipped over
0.9.9 moved into that shape without losing anything of the player's."""
from paths import ROOT  # noqa: F401
import json
import tempfile
import unittest
import unittest.mock
from pathlib import Path

import data_folder as df


def program(app):
    """A minimal app\\: run.py, scripts/components.py, two bundled patches."""
    (app / 'scripts').mkdir(parents=True)
    (app / 'run.py').write_text('# run')
    (app / 'scripts' / 'components.py').write_text('# components')
    (app / 'patches').mkdir()
    (app / 'patches' / 'CrashTeamRacing.xml').write_text('<new 60fps/>')
    (app / 'patches' / 'CrashTeamRacingOnline.xml').write_text('<online/>')


def old_install(top):
    """A folder used with 0.9.9: its program and the player's files, all at the top."""
    program(top)
    (top / 'patches' / 'CrashTeamRacing.xml').write_text('<old 60fps/>')       # an older copy of a bundled one
    (top / 'patches' / 'CrashTeamRacingOnline.xml').write_text('<online/>')   # the same as the new package's
    (top / 'patches' / 'BarraReservas.xml').write_text('<mine/>')             # the player's own
    for name in ('bin', 'python', 'lang', 'art'):
        (top / name).mkdir()
        (top / name / 'x').write_text('program')
    (top / 'bbport.default.ini').write_text('defaults')
    (top / 'bbport.ini').write_text('fps=144')
    (top / 'bbport.ini.lock').write_text('')
    (top / 'launcher.ini').write_text('nick=Ryu')
    (top / 'ryunet_online.key').write_text('k' * 64)
    (top / 'last_run_Ryu.log').write_text('log')
    (top / 'ryunet_matchmaking.txt').write_text('mm')
    for folder in ('user', 'mods', 'mod-state', 'content', 'out'):
        (top / folder / 'inner').mkdir(parents=True)
        (top / folder / 'inner' / 'file').write_text(folder)
    (top / 'fsr4_shaders').mkdir()
    (top / 'fsr4_shaders' / 'LICENSE-FSR4-v07.txt').write_text('fsr4')
    (top / 'CUSA13795-1.21').mkdir()                 # a game dump kept beside the port
    (top / 'my notes.txt').write_text('mine')        # something this module does not know


class LayoutTests(unittest.TestCase):
    def test_split(self):
        with tempfile.TemporaryDirectory() as d:
            top = Path(d).resolve()
            self.assertIsNone(df.split(top))           # 0.9.9: no app\
            program(top / 'app')
            self.assertEqual(df.split(top / 'app'), (top, top / 'data'))
            program(top / 'other')
            self.assertIsNone(df.split(top / 'other'))  # a source tree or an old folder is its own data folder

    def test_recomplaunchers_folder_takes_the_place_of_data(self):
        with tempfile.TemporaryDirectory() as d:
            top = Path(d).resolve()
            old_install(top)
            program(top / 'app')
            own = top / 'recompdata'
            with unittest.mock.patch.dict(df.os.environ, {'RECOMPLAUNCHER_DATA': str(own)}), \
                    unittest.mock.patch.object(df, 'recycle', lambda paths, log: 0):
                self.assertEqual(df.split(top / 'app'), (top, own))
                df.prepare(top / 'app', own, log=lambda m: None)
            self.assertEqual((own / 'bbport.ini').read_text(), 'fps=144')
            self.assertEqual((own / 'user' / 'inner' / 'file').read_text(), 'user')
            self.assertTrue((own / 'patches' / 'BarraReservas.xml').is_file())
            self.assertFalse((top / 'user').exists())
            self.assertFalse((top / 'data').exists())


class DroppedFilesTests(unittest.TestCase):
    def test_files_a_new_version_no_longer_has_are_deleted(self):
        with tempfile.TemporaryDirectory() as d:
            app, data = Path(d) / 'app', Path(d) / 'data'
            data.mkdir()

            def version(*names):
                for name in names:
                    (app / name).parent.mkdir(parents=True, exist_ok=True)
                    (app / name).write_text(name)
                (app / 'files.txt').write_text('\n'.join((*names, 'files.txt')) + '\n')
            quiet = {'log': lambda m: None}
            version('run.py', 'scripts/a.py', 'scripts/old.py', 'art/old/x.png')
            self.assertEqual(df.drop_dropped(app, data, **quiet), 0)     # the first time only notes the list
            (app / 'scripts/__pycache__').mkdir()
            (app / 'scripts/__pycache__/old.cpython-314.pyc').write_text('')
            (app / 'scripts/__pycache__/a.cpython-314.pyc').write_text('')
            (app / 'fsr4_shaders').mkdir()
            (app / 'fsr4_shaders/mine.bin').write_text('mine')
            version('run.py', 'scripts/A.py', 'scripts/new.py')
            self.assertEqual(df.drop_dropped(app, data, **quiet), 2)
            left = {p.relative_to(app).as_posix().lower() for p in app.rglob('*') if p.is_file()}
            self.assertEqual(left, {'run.py', 'files.txt', 'scripts/a.py', 'scripts/new.py', 'fsr4_shaders/mine.bin',
                                    'scripts/__pycache__/a.cpython-314.pyc'} | ({'scripts/a.py'}))
            self.assertFalse((app / 'art').exists())
            self.assertEqual(df.drop_dropped(app, data, **quiet), 0)

    def test_a_list_never_reaches_outside_the_program(self):
        with tempfile.TemporaryDirectory() as d:
            app, data = Path(d) / 'app', Path(d) / 'data'
            app.mkdir(), data.mkdir()
            (Path(d) / 'save').write_text('mine')
            (app / 'files.txt').write_text('run.py\n')
            (data / df.LAST_FILE_LIST).write_text('../save\n/save\nC:/save\na\\..\\..\\save\nx/../../save\n')
            self.assertEqual(df.drop_dropped(app, data, log=lambda m: None), 0)
            self.assertTrue((Path(d) / 'save').is_file())
            (app / 'files.txt').unlink()                    # an older package without a list: nothing is deleted
            (app / 'run.py').write_text('')
            (data / df.LAST_FILE_LIST).write_text('run.py\n')
            self.assertEqual(df.drop_dropped(app, data, log=lambda m: None), 0)
            self.assertTrue((app / 'run.py').is_file())


class MigrationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.top = Path(self.temp.name).resolve()
        old_install(self.top)
        program(self.top / 'app')
        self.removed = []

    def tearDown(self):
        self.temp.cleanup()

    def remove(self, paths, log):
        import shutil
        gone = [p for p in paths if p.exists()]
        self.removed += [p.name for p in gone]
        for p in gone:
            shutil.rmtree(p) if p.is_dir() else p.unlink()
        return len(gone)

    def migrate(self):
        return df.migrate(self.top, self.top / 'app', self.top / 'data', log=lambda m: None, remove=self.remove)

    def test_player_files_go_into_data(self):
        self.migrate()
        data = self.top / 'data'
        self.assertEqual((data / 'bbport.ini').read_text(), 'fps=144')
        self.assertEqual((data / 'launcher.ini').read_text(), 'nick=Ryu')
        self.assertEqual((data / 'ryunet_online.key').read_text(), 'k' * 64)
        self.assertTrue((data / 'last_run_Ryu.log').is_file())
        self.assertTrue((data / 'ryunet_matchmaking.txt').is_file())
        for folder in ('user', 'mods', 'mod-state', 'content', 'out'):
            self.assertEqual((data / folder / 'inner' / 'file').read_text(), folder)
            self.assertFalse((self.top / folder).exists())
        self.assertFalse((self.top / 'bbport.ini.lock').exists())

    def test_old_program_goes_and_the_rest_stays(self):
        self.migrate()
        for name in ('bin', 'python', 'lang', 'art', 'scripts', 'patches', 'run.py', 'bbport.default.ini'):
            self.assertIn(name, self.removed)
        # never the launcher's new program, the data, a game dump or an unknown file
        self.assertNotIn('app', self.removed)
        self.assertTrue((self.top / 'CUSA13795-1.21').is_dir())
        self.assertEqual((self.top / 'my notes.txt').read_text(), 'mine')

    def test_the_players_patches_are_kept(self):
        self.migrate()
        patches = self.top / 'data' / 'patches'
        self.assertEqual((patches / 'BarraReservas.xml').read_text(), '<mine/>')
        # the old version's copies of the package's patches go: the new package's come from app\ (an older copy
        # kept here would hide the update's fixes)
        self.assertFalse((patches / 'CrashTeamRacing.xml').exists())
        self.assertFalse((patches / 'CrashTeamRacingOnline.xml').exists())

    def test_fsr4_files_follow_the_program(self):
        self.migrate()
        self.assertTrue((self.top / 'app' / 'fsr4_shaders' / 'LICENSE-FSR4-v07.txt').is_file())

    def test_data_already_there_wins(self):
        data = self.top / 'data'
        (data / 'user' / 'inner').mkdir(parents=True)
        (data / 'user' / 'inner' / 'file').write_text('newer')
        (data / 'bbport.ini').write_text('fps=60')
        self.migrate()
        self.assertEqual((data / 'user' / 'inner' / 'file').read_text(), 'newer')
        self.assertEqual((data / 'bbport.ini').read_text(), 'fps=60')
        self.assertEqual((self.top / 'bbport.ini').read_text(), 'fps=144')   # left at the top, not lost

    def held(self, *names):
        """os.replace as Windows does while another program holds those files."""
        real = df.os.replace

        def replace(source, target):
            if Path(source).name in names:
                raise PermissionError(5, 'in use', str(source))
            real(source, target)
        return unittest.mock.patch.object(df.os, 'replace', replace)

    def test_a_save_in_use_stops_the_move_and_nothing_is_lost(self):
        data = self.top / 'data'
        with self.held('user'), self.assertRaises(df.Busy) as raised:
            df.migrate(self.top, self.top / 'app', data, log=lambda m: None, remove=self.remove, wait=0)
        self.assertEqual(raised.exception.names, ['user'])
        self.assertEqual((self.top / 'user' / 'inner' / 'file').read_text(), 'user')
        self.assertFalse((data / 'user').exists())
        self.assertTrue((data / 'mods' / 'inner' / 'file').is_file())   # the others went
        self.assertEqual(self.removed, [])                              # the old program waits: the next start goes on
        self.migrate()
        self.assertEqual((data / 'user' / 'inner' / 'file').read_text(), 'user')
        self.assertFalse((self.top / 'user').exists())
        self.assertIn('run.py', self.removed)

    def test_a_file_in_use_for_a_moment_is_tried_again(self):
        real, tries = df.os.replace, []

        def replace(source, target):
            if Path(source).name == 'user' and len(tries) < 2:
                tries.append(1)
                raise PermissionError(5, 'in use', str(source))
            real(source, target)
        with unittest.mock.patch.object(df.os, 'replace', replace):
            self.migrate()
        self.assertEqual(len(tries), 2)
        self.assertTrue((self.top / 'data' / 'user' / 'inner' / 'file').is_file())

    def test_a_cache_in_use_does_not_stop_the_launcher(self):
        with self.held('out'):
            df.migrate(self.top, self.top / 'app', self.top / 'data', log=lambda m: None, remove=self.remove, wait=0)
        self.assertTrue((self.top / 'out').is_dir())
        self.assertIn('run.py', self.removed)

    def test_the_old_bats_go_and_the_players_stay(self):
        ours = '@echo off\ncd /d "%~dp0"\npython run.py %*\n'
        (self.top / 'Jugar sin launcher.bat').write_text(ours)
        (self.top / '1-Mergear actualizacion.bat').write_text('echo mine')   # the name, not the content
        (self.top / 'Segunda instancia.bat').write_text(ours)
        df.drop_old_bats(self.top, log=lambda m: None, remove=self.remove)
        self.assertEqual(self.removed, ['Jugar sin launcher.bat'])

    def test_twice_changes_nothing_more(self):
        self.migrate()
        self.removed.clear()
        self.assertEqual(self.migrate(), [])
        self.assertEqual(self.removed, [])

    def test_a_fresh_folder_is_left_alone(self):
        with tempfile.TemporaryDirectory() as d:
            top = Path(d).resolve()
            program(top / 'app')
            (top / 'LEEME.txt').write_text('readme')
            self.assertEqual(df.migrate(top, top / 'app', top / 'data', log=lambda m: None, remove=self.remove), [])
            self.assertFalse((top / 'data').exists())
            self.assertEqual(self.removed, [])


class CompatTests(unittest.TestCase):
    def test_stand_ins_go(self):
        with tempfile.TemporaryDirectory() as d:
            top = Path(d)
            (top / 'bin').mkdir()
            for name in (df.COMPAT_MARK, 'VERSION', 'sacredfire.exe'):
                (top / 'bin' / name).write_text('')
            gone = []
            self.assertTrue(df.drop_compat(top, remove=lambda p, log: gone.extend(p) or len(p)))
            self.assertEqual(gone, [top / 'bin'])

    def test_a_real_bin_stays(self):
        with tempfile.TemporaryDirectory() as d:
            top = Path(d)
            (top / 'bin').mkdir()
            for name in (df.COMPAT_MARK, 'VERSION', 'sacredfire.exe', 'SDL3.dll'):
                (top / 'bin' / name).write_text('')
            self.assertFalse(df.drop_compat(top, remove=lambda p, log: self.fail('removed')))
            (top / 'bin' / df.COMPAT_MARK).unlink()
            (top / 'bin' / 'SDL3.dll').unlink()
            self.assertFalse(df.drop_compat(top, remove=lambda p, log: self.fail('removed')))


class PatchSyncTests(unittest.TestCase):
    def test_bundled_patches_are_kept_in_data(self):
        with tempfile.TemporaryDirectory() as d:
            app, data = Path(d) / 'app', Path(d) / 'data'
            program(app)
            df.sync_patches(app, data)
            patches = data / 'patches'
            self.assertEqual((patches / 'CrashTeamRacing.xml').read_text(), '<new 60fps/>')
            # the player edits one and adds one
            (patches / 'CrashTeamRacingOnline.xml').write_text('<edited/>')
            (patches / 'Mine.xml').write_text('<mine/>')
            # a new package: one patch changed, one dropped
            (app / 'patches' / 'CrashTeamRacing.xml').write_text('<newer 60fps/>')
            (app / 'patches' / 'CrashTeamRacingOnline.xml').unlink()
            df.sync_patches(app, data)
            self.assertEqual((patches / 'CrashTeamRacing.xml').read_text(), '<newer 60fps/>')
            self.assertEqual((patches / 'CrashTeamRacingOnline.xml').read_text(), '<edited/>')   # the player's now
            self.assertEqual((patches / 'Mine.xml').read_text(), '<mine/>')
            # a managed copy the package dropped goes
            (app / 'patches' / 'CrashTeamRacing.xml').unlink()
            df.sync_patches(app, data)
            self.assertFalse((patches / 'CrashTeamRacing.xml').exists())
            self.assertEqual(json.loads((patches / df.PATCH_MANIFEST).read_text()), {})


class ContentPlaceTests(unittest.TestCase):
    def test_the_content_package_goes_to_data(self):
        import os
        import builtin_content
        import components
        if os.name != 'nt':
            self.skipTest('the Windows folder')
        saved = components.ROOT
        try:
            with tempfile.TemporaryDirectory() as d:
                top = Path(d).resolve()
                program(top / 'app')
                components.ROOT = top / 'app'
                self.assertEqual(builtin_content.root(top / 'data'), top / 'data')
                self.assertEqual(builtin_content.root(None), top / 'data')
                self.assertEqual(builtin_content.root(top / 'session'), top / 'data')   # a tool's own data folder
                with unittest.mock.patch.dict(os.environ, {'RECOMPLAUNCHER_DATA': str(top / 'recompdata')}):
                    self.assertEqual(builtin_content.root(top / 'recompdata'), top / 'recompdata')
                components.ROOT = top
                self.assertEqual(builtin_content.root(top), top)   # 0.9.9: the port is its own data folder
        finally:
            components.ROOT = saved


if __name__ == '__main__':
    unittest.main()
