"""run.py gp_locked_items: the season's Grand Prix items a player has not won, from the server's /ryunet/theme."""
import importlib.util
import unittest
from pathlib import Path

spec = importlib.util.spec_from_file_location('run_for_gp', Path(__file__).resolve().parents[1] / 'run.py')
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)


class GPLocked(unittest.TestCase):
    def test_the_ones_not_won(self):
        self.assertEqual(run.gp_locked_items({'gp_items': [977, 972, 963], 'gp_won': [972]}), [963, 977])

    def test_nothing_from_the_server(self):
        self.assertEqual(run.gp_locked_items({}), [])
        self.assertEqual(run.gp_locked_items({'gp_items': '977'}), [])
        self.assertEqual(run.gp_locked_items({'gp_items': [977, True, 'x', -1, 70000]}), [977])


if __name__ == '__main__':
    unittest.main()
