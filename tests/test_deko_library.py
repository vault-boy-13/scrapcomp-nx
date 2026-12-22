"""Exercise the offline SDK2 checks without game inputs or a GPU."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from build_deko_shaders import verify_library


def program(key, fragment_stage=1):
    def stage(kind):
        return struct.pack('<4s6I', b'DKSH', 24, 256, 256, 24, 1, kind).ljust(512, b'\0')
    return struct.pack('<QII', key, 512, 512) + stage(0) + stage(fragment_stage)


class LibraryTest(unittest.TestCase):
    def check_bytes(self, data):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'deko-shaders.bin'
            path.write_bytes(data)
            return verify_library(path)

    def test_ordered(self):
        self.assertEqual(self.check_bytes(struct.pack('<4sI', b'SDK2', 2) + program(1) + program(2)), 2)

    def test_invalid(self):
        one = struct.pack('<4sI', b'SDK2', 1)
        two = struct.pack('<4sI', b'SDK2', 2)
        for data in (b'', b'SDK2' + bytes(4), one + program(1)[:-1], one + program(1) + b'x',
                     one + program(1, 0), two + program(1) * 2, two + program(2) + program(1),
                     one + program(1).replace(b'DKSH', b'XXXX')):
            with self.subTest(length=len(data)), self.assertRaises(ValueError):
                self.check_bytes(data)


if __name__ == '__main__':
    unittest.main()
