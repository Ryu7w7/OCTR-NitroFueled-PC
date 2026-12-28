"""run.py's watch over Vulkan's start-up: a game stuck on a black window (no GPU opened) starts again
without the overlay layers; a normal start is left alone."""
from paths import ROOT
import io
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(ROOT))
import run  # noqa: E402


def sleeper(seconds):
    return subprocess.Popen([sys.executable, '-c', f'import time; time.sleep({seconds})'])


class TakenRangeTests(unittest.TestCase):
    def test_only_this_code_and_only_some_times(self):
        self.assertTrue(run.retry_taken_range(run.RANGE_TAKEN_CODE, 0))
        self.assertTrue(run.retry_taken_range(run.RANGE_TAKEN_CODE, run.RANGE_TAKEN_TRIES - 1))
        self.assertFalse(run.retry_taken_range(run.RANGE_TAKEN_CODE, run.RANGE_TAKEN_TRIES))
        # 21 is also a memory failure in the middle of a race
        for code in (0, 20, 21, 22, 23, 24, run.RESTART_CODE):
            self.assertFalse(run.retry_taken_range(code, 0))

    def test_a_fault_while_starting_is_tried_again_twice(self):
        self.assertTrue(run.retry_failed_start(3, 10, 0))
        self.assertTrue(run.retry_failed_start(3, 10, 1))
        self.assertFalse(run.retry_failed_start(3, 10, 2))

    def test_not_later_and_not_another_code(self):
        self.assertFalse(run.retry_failed_start(3, run.START_FAULT_SECONDS, 0))
        for code in (0, 1, 25, 75):
            self.assertFalse(run.retry_failed_start(code, 10, 0))


class DirectX11StartTests(unittest.TestCase):
    def test_a_gpu_lost_while_starting_is_tried_again(self):
        self.assertTrue(run.retry_failed_start(run.GPU_LOST_CODE, 10, 0, d3d11=True))
        self.assertFalse(run.retry_failed_start(run.GPU_LOST_CODE, 10, run.START_FAULT_TRIES, d3d11=True))
        self.assertFalse(run.retry_failed_start(run.GPU_LOST_CODE, 10, 0))  # Vulkan's own starts go on as they were

    def test_after_intels_compiler_crashed_no_shader_is_made_ahead(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            note = run.d3d11_on_demand(out)
            crash = {'kind': 'read access', 'target': 'null+0x14', 'where': 'igc64.dll+0x1b052af'}
            self.assertFalse(run.d3d11_note_compiler(out, {'kind': 'read access', 'where': 'guest offset 0x19f7e4'}, '1.2'))
            self.assertFalse(run.d3d11_note_compiler(out, None, '1.2'))
            self.assertFalse(note.exists())
            self.assertTrue(run.d3d11_note_compiler(out, crash, '1.2'))
            self.assertFalse(run.d3d11_note_compiler(out, None, '1.2'))  # a good session: it stays
            self.assertFalse(run.d3d11_note_compiler(out, None, None))
            self.assertTrue(note.exists())
            self.assertFalse(run.d3d11_note_compiler(out, None, '1.3'))  # another driver: tried again
            self.assertFalse(note.exists())


class ReportLinesTests(unittest.TestCase):
    """The frame times stay out of the log and reach the performance report (not so from v0.9.5 to v0.9.9)."""
    def setUp(self):
        self.kept = run.PERF, run.LOG, os.environ.pop('BB_PERF_LOG', None)
        run.PERF, run.LOG = run.perf_report.Collector(), io.StringIO()

    def tearDown(self):
        run.PERF, run.LOG, asked = self.kept
        if asked is not None:
            os.environ['BB_PERF_LOG'] = asked

    def test_frame_times_go_to_the_report_only(self):
        run.emit('Perf: frames 600 ms 5000.0 worst 20.0 long 0 h 0,0,600,0,0,0,0,0,0,0,0,0,0,0\n')
        self.assertEqual(run.LOG.getvalue(), '')
        self.assertEqual(run.PERF.report({})['overall']['avg_fps'], 120.0)

    def test_the_log_keeps_them_when_asked(self):
        os.environ['BB_PERF_LOG'] = '1'
        try:
            run.emit('Perf: frames 600 ms 5000.0 worst 20.0 long 0 h 0,0,600,0,0,0,0,0,0,0,0,0,0,0\n')
        finally:
            del os.environ['BB_PERF_LOG']
        self.assertIn('Perf: frames 600', run.LOG.getvalue())


class VulkanStartTests(unittest.TestCase):
    def setUp(self):
        self.said = []
        self.say = run.say
        run.say = self.said.append
        self.seconds = run.VULKAN_START_SECONDS
        run.VULKAN_START_SECONDS = 1

    def tearDown(self):
        run.say = self.say
        run.VULKAN_START_SECONDS = self.seconds
        run.VULKAN_START.update(window=0.0, ready=False, layers='')

    def test_hung_start_is_retried_without_layers(self):
        run.emit('Window: 1467x825 logical\n')
        run.emit('Vulkan: starting (loader 1.4.0); layers installed: VK_LAYER_OBS_hook\n')
        run.VULKAN_START['window'] -= 5
        process = sleeper(30)
        started = time.time()
        self.assertTrue(run.watch_vulkan_start(process, {}))
        self.assertLess(time.time() - started, 10)
        self.assertIsNotNone(process.poll())  # closed
        self.assertIn('VK_LAYER_OBS_hook', self.said[0])

    def test_normal_start_is_left_alone(self):
        run.emit('Window: 1467x825 logical\n')
        run.emit('GPU: NVIDIA GeForce GTX 1650, 3935 MiB VRAM; NVIDIA 610.88, Vulkan 1.4.341\n')
        run.VULKAN_START['window'] -= 5
        self.assertFalse(run.watch_vulkan_start(sleeper(2), {}))
        self.assertEqual(self.said, [])

    def test_second_hang_is_only_reported(self):
        run.emit('Window: 1467x825 logical\n')
        run.VULKAN_START['window'] -= 5
        self.assertFalse(run.watch_vulkan_start(sleeper(3), {'VK_LOADER_LAYERS_DISABLE': '~implicit~'}))
        self.assertEqual(len(self.said), 1)
        self.assertIn('driver', self.said[0])


if __name__ == '__main__':
    unittest.main()
