"""Check the Native Vulkan fur output contract without requiring any game files."""
import struct
import sys
import unittest
from unittest.mock import patch

from paths import ROOT

with patch.object(sys, 'path', [str(ROOT / 'third_party/gcn2hlsl'), *sys.path]):
    import gcn2hlsl as translator


def program(words):
    return struct.pack(f'<{len(words)}I8sI4x', *words, b'OrbShdr\x01', len(words) * 4 << 8)


def translate(name='Fur_460dc495_gs', vertices=24, d3d=False):
    # Three emits, one cut, a conditional branch back to the first emit and endpgm.
    gs = program([0xbf900022] * 3 + [0xbf900012, 0xbf85fffb, 0xbf810000])
    # Load the ring descriptor and read the second attribute at the requested stride.
    copy = program([0xc0800100, 0xe0300000 | (vertices * 64), 0x80000000, 0xbf810000])
    slot = dict(usage=translator.U_IGT, reg=0, api=0, flags=0)
    meta = dict(name=name, gnm=dict(copy=dict(regs={}, slots=[slot]), regs={}))
    with patch.object(translator, 'SWIZZLE_IN_SHADER', d3d):
        return translator.translate_gs(gs.ljust(256, b'\0') + copy, meta)


class NativeFurTests(unittest.TestCase):
    def test_base_and_shells(self):
        text, gs = translate()
        self.assertEqual(gs.ring['max_vert'], 24)
        self.assertEqual(gs.ring['out_verts'], 21)
        self.assertLessEqual(gs.ring['out_verts'] * translator.GS_OUT_SCALARS, 1024)
        self.assertIn('[instance(2)]', text)
        self.assertIn('[maxvertexcount(21)]', text)
        self.assertIn('uint furPass : SV_GSInstanceID', text)
        self.assertIn('li1_ < (furPass == 0u ? 1u : 8u)', text)
        self.assertIn('bool emitLayer = (li1_ == 0u) == (furPass == 0u)', text)
        self.assertIn('if (!(scc)) break;', text)  # Shorter layer counts still terminate.
        writes = [line for line in text.splitlines() if 'stream.' in line]
        self.assertEqual(sum('Append' in line for line in writes), 3)
        self.assertEqual(sum('RestartStrip' in line for line in writes), 1)
        self.assertTrue(all('if (emitLayer)' in line for line in writes))

    def test_other_paths_are_unchanged(self):
        for options in (dict(name='Fur_7036934a_gs'), dict(vertices=6), dict(d3d=True)):
            with self.subTest(**options):
                text, gs = translate(**options)
                self.assertNotIn('SV_GSInstanceID', text)
                self.assertNotIn('emitLayer', text)
                self.assertNotIn('[instance(', text)
                self.assertEqual(gs.ring['out_verts'], min(gs.ring['max_vert'],
                                                         1024 // translator.GS_OUT_SCALARS))
