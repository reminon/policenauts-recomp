"""A disc dumped as one image and as one image per track must read the same."""
import os
import subprocess
import tempfile
import unittest

RUNTIME = os.path.join(os.path.dirname(__file__), "..", "runtime")

# cdrom.c is included, to reach the play position.
HARNESS = r'''
#include "cdrom.c"
int main(int argc, char **argv) {
    cdrom_load(argv[1]);
    printf("tracks %d leadout %u starts", track_count, leadout);
    for (int t = 1; t <= track_count; t++) printf(" %u", tracks[t].start);
    uint8_t data[2048];
    cdrom_read(3, 0, data, sizeof data);
    printf(" data %u\n", data[0]);
    for (int t = 2; t <= track_count; t++) { /* the first samples of each audio track */
        int16_t out[4] = {0};
        play_from = tracks[t].start, play_length = 1, played = 0, playing = 1;
        cdrom_audio(out, 2);
        printf("%d %d %d %d\n", out[0], out[1], out[2], out[3]);
    }
    return argc > 2;
}
'''

SECTOR = 2352


def sectors(value, count):
    return bytes([value]) * (SECTOR * count)


class CueTest(unittest.TestCase):
    def test_one_image_and_one_per_track(self):
        data = b"".join(bytes([n]) * SECTOR for n in range(1, 11))
        second = sectors(0, 2) + sectors(0x22, 5)  # two sectors of pregap
        third = sectors(0, 2) + sectors(0x33, 4)
        with tempfile.TemporaryDirectory() as folder:
            def write(name, content):
                with open(os.path.join(folder, name), "wb") as handle:
                    handle.write(content)

            write("whole.bin", data + second + third)
            write("t1.bin", data), write("T2.BIN", second), write("t3.bin", third)
            write("whole.cue", b'''FILE "whole.bin" BINARY
  TRACK 01 MODE1/2352
    INDEX 01 00:00:00
  TRACK 02 AUDIO
    INDEX 00 00:00:10
    INDEX 01 00:00:12
  TRACK 03 AUDIO
    INDEX 00 00:00:17
    INDEX 01 00:00:19
''')
            write("split.cue", b'''FILE "t1.bin" BINARY
  TRACK 01 MODE1/2352
    INDEX 01 00:00:00
FILE "t2.bin" BINARY
  TRACK 02 AUDIO
    INDEX 00 00:00:00
    INDEX 01 00:00:02
FILE "t3.bin" BINARY
  TRACK 03 AUDIO
    INDEX 00 00:00:00
    INDEX 01 00:00:02
''')
            harness = os.path.join(folder, "harness.c")
            write("harness.c", HARNESS.encode())
            program = os.path.join(folder, "harness")
            subprocess.run(["gcc", "-Wl,--unresolved-symbols=ignore-all", "-I", RUNTIME,
                            harness, "-o", program], check=True)
            whole, split = (subprocess.run([program, os.path.join(folder, name)], check=True,
                                           capture_output=True, text=True).stdout
                            for name in ("whole.cue", "split.cue"))
        self.assertEqual(whole, split)
        self.assertEqual(split.splitlines(), ["tracks 3 leadout 23 starts 0 12 19 data 4",
                                              "8738 8738 8738 8738", "13107 13107 13107 13107"])


if __name__ == "__main__":
    unittest.main()
