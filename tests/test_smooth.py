import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# A picture in a window (rows 32-283) of a black screen, moved two lines a step.
PROGRAM = r"""
#include <assert.h>
#include <string.h>
#include "machine.h"
static uint8_t screen[400][1920], out[1600][1920];
static void draw(int scroll) {
    memset(screen, 0, sizeof screen);
    for (int y = 32; y < 284; y++)
        for (int x = 0; x < 1920; x++) screen[y][x] = (uint8_t)((y + scroll) * 7 % 251 + 2);
}
static int feed(int scroll, int frames) {
    int steps = 0;
    draw(scroll);
    for (int i = 0; i < frames; i++) steps += smooth_frame(screen[0], out[0]);
    return steps;
}
/* The value shown at output row `row` is that of picture line `line`. */
static int shows(int row, int line) { return out[row][0] == (uint8_t)(line * 7 % 251 + 2); }
int main(void) {
    assert(feed(0, 10) == 0);
    assert(feed(2, 10) == 1);          /* first step: shown at once */
    assert(shows(100 * 4, 102));
    assert(feed(4, 1) == 1);           /* a pan: one tenth of the step */
    assert(shows(100 * 4, 102));
    for (int i = 0; i < 4; i++) smooth_frame(screen[0], out[0]);
    assert(shows(100 * 4, 103));       /* half way */
    assert(out[10 * 4][0] == 0 && out[300 * 4][0] == 0);
    assert(shows(283 * 4 + 3, 283 + 4 - 1) || shows(283 * 4 + 3, 283 + 4));
    for (int i = 0; i < 5; i++) smooth_frame(screen[0], out[0]);
    assert(shows(100 * 4, 104));
    for (int y = 0; y < 400; y++)
        for (int i = 0; i < 4; i++) assert(!memcmp(out[y * 4 + i], screen[y], 1920));
    assert(feed(6, 9) == 1);           /* two rows written ahead of a step keep the pan */
    memset(screen[282], 1, 2 * 1920);
    assert(smooth_frame(screen[0], out[0]) == 0 && out[282 * 4][0] != 0);
    assert(feed(8, 1) == 1 && shows(100 * 4, 106));
    for (int i = 0; i < 4; i++) smooth_frame(screen[0], out[0]);
    assert(shows(100 * 4, 107));
    assert(feed(10, 10) == 1);         /* a caption that holds its place is not moved */
    draw(12);
    memset(screen[100] + 30, 1, 30);
    memset(screen[101] + 30, 1, 30);
    assert(smooth_frame(screen[0], out[0]) == 1);
    for (int i = 0; i < 9; i++) smooth_frame(screen[0], out[0]);
    draw(14);
    memset(screen[100] + 30, 1, 30);
    memset(screen[101] + 30, 1, 30);
    assert(smooth_frame(screen[0], out[0]) == 1);
    for (int i = 0; i < 4; i++) smooth_frame(screen[0], out[0]);
    for (int i = 0; i < 4; i++) assert(out[400 + i][30] == 1 && out[404 + i][30] == 1);
    memset(screen, 9, sizeof screen);  /* a cut is not a pan */
    assert(smooth_frame(screen[0], out[0]) == 0 && out[800][0] == 9);
    return 0;
}
"""


@unittest.skipUnless(shutil.which("gcc"), "needs gcc")
class SmoothPans(unittest.TestCase):
    def test_in_between_positions(self):
        with tempfile.TemporaryDirectory() as folder:
            source = os.path.join(folder, "test.c")
            with open(source, "w") as handle:
                handle.write(PROGRAM)
            program = os.path.join(folder, "test")
            runtime = os.path.join(ROOT, "runtime")
            subprocess.run(["gcc", "-O1", "-I", runtime, source, os.path.join(runtime, "smooth.c"), "-o", program],
                           check=True)
            subprocess.run([program], check=True)


if __name__ == "__main__":
    unittest.main()
