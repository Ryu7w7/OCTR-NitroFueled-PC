"""tools/sound_level.py: a game sound turned down in place, frame by frame. A made-up sound; no game files."""
import struct
import sys
import unittest

from paths import ROOT

sys.path.insert(0, str(ROOT / 'tools'))
import sound_level as level  # noqa: E402

HEAD = {'stereo': b'\xff\xfb\x94\x00', 'mono': b'\xff\xfb\x94\xc0', 'low rate': b'\xff\xf3\x84\x00', 'low mono': b'\xff\xf3\x84\xc0'}


def frame(head, gains, part=100):
    """a frame whose granules have these gains; part: the size of each one's sound (0: silence)"""
    size, blocks = level.frame_length(head, 0), level.gain_bits(head, 0)
    assert len(blocks) == len(gains)
    value = int.from_bytes(head, 'big') << 8 * (size - 4)
    for block, gain in zip(blocks, gains):
        value |= part << 8 * size - block - 12 | 0x1FF << 8 * size - block - 21 | gain << 8 * size - block - 29
    return bytearray(value.to_bytes(size, 'big'))


def sound(frames, before=b'IGZ' * 5):
    body = b''.join(bytes(f) + b'\0' * (-len(f) % 16) for f in frames)
    header = b'FSB5' + struct.pack('<6I', 1, 1, 8, 4, len(body), level.MPEG)
    return before + header.ljust(60, b'\0') + bytes(12) + body + b'after'


class SoundLevelTests(unittest.TestCase):
    def test_every_granule_goes_down_and_nothing_else_changes(self):
        for name, head in HEAD.items():
            with self.subTest(name):
                count = len(level.gain_bits(head, 0))
                self.assertEqual(count, {'stereo': 4, 'mono': 2, 'low rate': 2, 'low mono': 1}[name])
                a, b = list(range(150, 150 + count)), list(range(200, 200 + count))
                data = sound([frame(head, a), frame(head, b)])
                self.assertEqual(level.lower(data, 6), sound([frame(head, [g - 6 for g in a]), frame(head, [g - 6 for g in b])]))
                self.assertEqual(level.lower(level.lower(data, 6), -6), data)

    def test_silence_stays_and_the_ends_hold(self):
        head = HEAD['stereo']
        silent = sound([frame(head, [210] * 4, part=0)])
        self.assertEqual(level.lower(silent, 6), silent)
        self.assertEqual(level.lower(sound([frame(head, [2, 9, 0, 255])]), 6), sound([frame(head, [0, 3, 0, 249])]))
        self.assertEqual(level.lower(sound([frame(head, [2, 9, 0, 255])]), -6), sound([frame(head, [8, 15, 6, 255])]))

    def test_each_sound_of_a_file(self):
        head = HEAD['mono']
        two = sound([frame(head, [150, 151])]) + sound([frame(head, [200, 201])], b'FS')
        self.assertEqual(level.lower(two, 2), sound([frame(head, [148, 149])]) + sound([frame(head, [198, 199])], b'FS'))

    def test_other_sounds_are_refused(self):
        head = HEAD['stereo']
        good = sound([frame(head, [180] * 4)])
        for bad in (b'nothing here', good.replace(struct.pack('<I', level.MPEG), struct.pack('<I', 2), 1), good[:200],
                    sound([b'\x01' * 32]), sound([bytes(32)]), sound([frame(b'\xff\xfb\x94\x00', [180] * 4)[:1] + b'\xfa' +
                                                                      frame(head, [180] * 4)[2:]])):
            with self.assertRaises(ValueError):
                level.lower(bad, 3)


if __name__ == '__main__':
    unittest.main()
