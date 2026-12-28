"""runtime/pointer.c against a stand-in for the game's cursor."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

RUNTIME = pathlib.Path(__file__).resolve().parent.parent / "runtime"

HARNESS = r"""
#include <assert.h>
#include <stdint.h>
#include "machine.h"

static uint8_t mem[0x40000];
static int x = 600, y = 20, moves, pressed;

static void put(int at, int v) { mem[0x22760 + at] = (uint8_t)v; mem[0x22760 + at + 1] = (uint8_t)(v >> 8); }
int mouse_idle(void) { return 1; }
void mouse_move(int dx, int dy) { /* the game clamps to the screen */
    moves++;
    x += dx; y += dy;
    x = x < 0 ? 0 : x > 623 ? 623 : x;
    y = y < 0 ? 0 : y > 383 ? 383 : y;
}
void mouse_buttons(int left, int right) { pressed += left; assert(!right); }

static void run(int frames) {
    while (frames--) { put(0x54bc, x); put(0x54be, y); pointer_frame(mem); }
}

int main(void) {
    put(0x535c, 1); /* cursor shown: it goes to the finger, then is clicked */
    pointer_tap(40, 300);
    run(3);
    assert(!pressed);
    run(30);
    assert(x == 40 && y == 300 && pressed == 6);

    pressed = moves = 0; /* a place the cursor cannot reach is still clicked */
    pointer_tap(639, 399);
    run(80);
    assert(x == 623 && y == 383 && pressed == 6);

    put(0x535c, 0); /* no cursor: only a click */
    pressed = moves = 0;
    pointer_tap(10, 10);
    run(10);
    assert(!moves && pressed == 6);
    return 0;
}
"""


class PointerTest(unittest.TestCase):
    def test_tap(self):
        compiler = shutil.which("cc")
        if not compiler:
            self.skipTest("no C compiler")
        with tempfile.TemporaryDirectory() as directory:
            source = pathlib.Path(directory, "harness.c")
            program = pathlib.Path(directory, "harness")
            source.write_text(HARNESS)
            subprocess.run([compiler, "-I", str(RUNTIME), "-I", str(RUNTIME.parent / "tools" / "pndis"),
                            str(source), str(RUNTIME / "pointer.c"), "-o", str(program)], check=True)
            subprocess.run([str(program)], check=True)


if __name__ == "__main__":
    unittest.main()
