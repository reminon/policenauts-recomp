"""Which way a smooth pan moves, and that sideways ones are widened."""
import ctypes
import os
import random
import shutil
import subprocess
import tempfile
import unittest

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
WIDTH, HEIGHT, SCALE, PERIOD = 640, 400, 4, 8


@unittest.skipUnless(shutil.which("gcc"), "needs gcc")
class SmoothDirections(unittest.TestCase):
    def library(self, directory):
        """A fresh copy, since the pan in progress is kept between frames."""
        path = os.path.join(directory, "smooth.so")
        subprocess.check_call(["gcc", "-O2", "-shared", "-fPIC", "-I", os.path.join(root, "runtime"), "-o", path,
                               os.path.join(root, "runtime", "smooth.c")])
        return ctypes.CDLL(path)

    def check(self, dx, dy):
        random.seed(1)
        world = random.randbytes((WIDTH + 64) * (HEIGHT + 64))

        def picture(step):
            out = bytearray()
            for y in range(HEIGHT):
                start = (y + 32 + dy * step) * (WIDTH + 64) + 32 + dx * step
                for value in world[start:start + WIDTH]:
                    out += bytes((value, value, value))
            return bytes(out)

        with tempfile.TemporaryDirectory() as directory:
            library = self.library(directory)
            out = ctypes.create_string_buffer(WIDTH * HEIGHT * SCALE * 3)
            width, height = ctypes.c_int(), ctypes.c_int()
            pictures = [picture(step) for step in range(4)]
            for frame in range(4 * PERIOD):
                library.smooth_frame(pictures[frame // PERIOD], out, ctypes.byref(width), ctypes.byref(height))
                step, part = divmod(frame, PERIOD)
                if step < 3 or part != PERIOD // 2:
                    continue
                # Half way through the third step: half way between pictures 2 and 3.
                self.assertEqual((width.value, height.value),
                                 (WIDTH * SCALE, HEIGHT) if dx else (WIDTH, HEIGHT * SCALE))
                shift = (dx or dy) * SCALE * (part + 1) // PERIOD
                x, y = 300, 200
                u = (x if dx else y) * SCALE + 1
                at = (y * width.value + u) if dx else (u * width.value + x)
                source = (u + shift) // SCALE
                before = pictures[2]
                expected = before[(y * WIDTH + source) * 3] if dx else before[(source * WIDTH + x) * 3]
                self.assertEqual(out.raw[at * 3], expected)

    def test_left(self):
        self.check(2, 0)

    def test_right(self):
        self.check(-2, 0)

    def test_up(self):
        self.check(0, 2)

    def test_down(self):
        self.check(0, -2)


if __name__ == "__main__":
    unittest.main()
