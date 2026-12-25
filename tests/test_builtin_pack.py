"""tools/builtin_pack.py rules that need no game data."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))

try:
    import builtin_pack  # noqa: E402
except ImportError as error:        # Pillow, which only the packer needs
    raise unittest.SkipTest(str(error))


class GameTextsTests(unittest.TestCase):
    def test_the_games_texts_are_never_replaced_whole(self):
        """The content's texts go in its registration: a whole game .lng would keep every player mod that renames
        a racer out of the launch."""
        registration = {'kind': 'game_file', 'target': 'archives/update4.pak', 'payload': 'assets/x'}
        other = {'kind': 'archive_asset', 'archive': 'update2.pak', 'asset': 'looseData/systemData.igz'}
        builtin_pack.game_texts_kept([registration, other])
        texts = {'kind': 'archive_asset', 'archive': 'update2.pak', 'asset': 'looseData/systemData_en.lng'}
        with self.assertRaisesRegex(ValueError, 'systemData_en.lng'):
            builtin_pack.game_texts_kept([registration, other, texts])


if __name__ == '__main__':
    unittest.main()
