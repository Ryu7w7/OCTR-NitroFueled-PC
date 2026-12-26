"""scripts/portal_lens.py: the lens of the game's last pass gets its fourth number, and nothing else does."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'scripts'))
import portal_lens  # noqa: E402

HEAD = '    s16 = cb0[4].x;\n    s17 = cb0[4].y;\n    s20 = cb0[5].x;\n'
LENS = ('    v4 = asuint(mad(asfloat(v4), asfloat(v5), asfloat(s20)));\n'
        '    v{0} = asuint(asfloat(s1{2}) * asfloat(v{0}));\n    v{1} = asuint(asfloat(s1{3}) * asfloat(v{1}));\n'
        '    v{0} = asuint(mad(asfloat(v{0}), asfloat(v4), asfloat(s18)));\n'
        '    v{1} = asuint(mad(asfloat(v{1}), asfloat(v4), asfloat(s19)));\n')


class PortalLensTests(unittest.TestCase):
    def test_both_orders(self):
        for order in ((0, 1, 6, 7), (1, 0, 7, 6)):
            text = portal_lens.twisted(HEAD + LENS.format(*order) + '    end;\n')
            self.assertIn('tx_ = asfloat(v0), ty_ = asfloat(v1)', text)
            self.assertIn('asfloat(cb0[5].w)', text)
            self.assertEqual([line for line in text.split('\n') if '_' not in line and 'clamp' not in line],
                             (HEAD + LENS.format(*order) + '    end;\n').split('\n'))  # the game's lines stay

    def test_no_lens(self):
        self.assertIsNone(portal_lens.twisted(HEAD))
        self.assertIsNone(portal_lens.twisted(LENS.format(0, 1, 6, 7)))  # not from the numbers of the lens


if __name__ == '__main__':
    unittest.main()
