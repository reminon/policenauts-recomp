"""Builds a tiny overlaid executable in memory and disassembles it."""
import struct
import unittest

from pndis.image import load
from pndis.walk import walk


def program():
    header = 0x40
    # resident segment 0: far call into the overlay stub, then exit
    code = bytes.fromhex("9a 20 00 02 00 cb".replace(" ", "")).ljust(0x20, b"\0")
    # stub at paragraph 2 with one entry at overlay offset 0
    stub = struct.pack("<2sHIHHH", b"\xcd\x3f", 0, 0, 0x20, 0, 1).ljust(0x20, b"\0")
    stub += b"\xcd\x3f" + struct.pack("<HB", 0, 0)
    image = (code + stub).ljust(0x80, b"\0")
    segments = struct.pack("<4H", 0, 6, 1, 0) + struct.pack("<4H", 2, 0, 3, 0)
    # overlay: cmp bx,1 / ja ret / shl bx,1 / jmp cs:[bx+table] / table / two cases / ret
    overlay = bytes.fromhex("83fb01770b d1e3 2effa70c00 1000 1100 c3 c3 c3".replace(" ", ""))
    overlay = overlay.ljust(0x20, b"\0")

    image_end = header + len(image)
    block = (image_end + 15) & ~15
    table_offset = block + 16 + len(overlay)
    mz = struct.pack("<14H", 0x5A4D, image_end % 512, image_end // 512 + 1, 1, header // 16,
                     0, 0, 0, 0x80, 0, 0, 0, 0x20, 0)
    mz = mz.ljust(0x20, b"\0") + struct.pack("<2H", 3, 0)
    data = mz.ljust(header, b"\0") + image
    data = data.ljust(block, b"\0") + struct.pack("<4sIIi", b"FBOV", len(overlay), table_offset, 2)
    return data + overlay + segments


class WalkTest(unittest.TestCase):
    def test_overlay_call_and_dense_switch(self):
        result = walk(load(program()))
        self.assertEqual(result.unresolved, {})
        self.assertEqual(result.bad, {})
        (table, targets), = result.tables.values()
        self.assertEqual((table, targets), (0x0C, [0x10, 0x11]))
        self.assertIn((("ovl", 1), 0x11), result.instructions)


if __name__ == "__main__":
    unittest.main()
