#!/usr/bin/env python3
"""Get NEC's PC-9801-86 sound driver out of its MS-DOS 6.2 update.

usage: necdrv.py updos62.exe OUTPUT.SYS

The update is an LHA self-extracting archive. Its avsdrv.sy_ member is a file
compressed for MS-DOS EXPAND; inside is a loader carrying the drivers in NEC's
own LZ format. The output is the /86 driver, byte for byte what "AVSDRV //"
writes as avs_86.org. Nothing from the update is run.
"""
import hashlib
import struct
import sys

# The /86 driver of the 1996 update, so that any other input is refused.
DRIVER_MD5 = "005999845706416d0817f18a476d60ee"


class Bits:
    def __init__(self, data):
        self.data, self.at, self.held, self.count = data, 0, 0, 0

    def peek(self, n):
        while self.count < n:
            byte = self.data[self.at] if self.at < len(self.data) else 0
            self.held = (self.held << 8 | byte) & 0xFFFFFFFF
            self.at += 1
            self.count += 8
        return self.held >> (self.count - n) & ((1 << n) - 1)

    def take(self, n):
        if not n:
            return 0
        value = self.peek(n)
        self.count -= n
        return value


class Huffman:
    """A canonical code given by its lengths, or a single symbol with no bits."""

    def __init__(self, lengths=(), only=None):
        self.only, self.codes, code = only, {}, 0
        for length in range(1, 17):
            for symbol, size in enumerate(lengths):
                if size == length:
                    self.codes[length, code] = symbol
                    code += 1
            code <<= 1

    def read(self, bits):
        if self.only is not None:
            return self.only
        code = 0
        for length in range(1, 17):
            code = code << 1 | bits.take(1)
            if (length, code) in self.codes:
                return self.codes[length, code]
        raise ValueError("bad Huffman code")


def read_small(bits, count_bits, gap_at):
    """The code for the code lengths, and the code for match distances."""
    n = bits.take(count_bits)
    if not n:
        return Huffman(only=bits.take(count_bits))
    lengths = []
    while len(lengths) < n:
        length = bits.take(3)
        if length == 7:
            while bits.take(1):
                length += 1
        lengths.append(length)
        if len(lengths) == gap_at:
            lengths += [0] * bits.take(2)
    return Huffman(lengths)


def read_literals(bits, small):
    n = bits.take(9)
    if not n:
        return Huffman(only=bits.take(9))
    lengths = []
    while len(lengths) < n:
        symbol = small.read(bits)
        if symbol == 0:
            lengths.append(0)
        elif symbol == 1:
            lengths += [0] * (bits.take(4) + 3)
        elif symbol == 2:
            lengths += [0] * (bits.take(9) + 20)
        else:
            lengths.append(symbol - 2)
    return Huffman(lengths)


def lh5(data, size):
    """LHA's -lh5- method: blocks of Huffman-coded literals and matches."""
    bits, out, left = Bits(data), bytearray(), 0
    while len(out) < size:
        if not left:
            left = bits.take(16)
            literals = read_literals(bits, read_small(bits, 5, 3))
            distances = read_small(bits, 4, -1)
        left -= 1
        symbol = literals.read(bits)
        if symbol < 256:
            out.append(symbol)
            continue
        width = distances.read(bits)
        distance = width if width < 2 else (1 << (width - 1)) + bits.take(width - 1)
        for _ in range(symbol - 253):
            out.append(out[-distance - 1] if distance < len(out) else 0x20)
    return bytes(out)


def lha_member(archive, name):
    """The contents of a level 2 member of an LHA archive."""
    found = archive.find(b"-lh5-")
    while found >= 0:
        base = found - 2
        header_size, = struct.unpack_from("<H", archive, base)
        packed, size = struct.unpack_from("<II", archive, base + 7)
        if archive[base + 20] == 2:
            at = base + 24
            length, = struct.unpack_from("<H", archive, at)
            while length:
                if archive[at + 2] == 1 and archive[at + 3:at + length].lower() == name:
                    start = base + header_size
                    return lh5(archive[start:start + packed], size)
                at += length
                length, = struct.unpack_from("<H", archive, at)
        found = archive.find(b"-lh5-", found + 1)
    raise ValueError("no %s in the archive" % name.decode())


def expand(data):
    """MS-DOS COMPRESS.EXE's SZDD format."""
    if data[:9] != b"SZDD\x88\xf0'3A":
        raise ValueError("not an SZDD file")
    size, = struct.unpack_from("<I", data, 10)
    ring, at, out, i = bytearray(b" " * 4096), 4096 - 16, bytearray(), 14

    def put(byte):
        nonlocal at
        out.append(byte)
        ring[at] = byte
        at = (at + 1) & 4095

    while len(out) < size:
        flags = data[i]
        i += 1
        for bit in range(8):
            if len(out) >= size:
                break
            if flags >> bit & 1:
                put(data[i])
                i += 1
            else:
                start = data[i] | (data[i + 1] & 0xF0) << 4
                for k in range((data[i + 1] & 15) + 3):
                    put(ring[(start + k) & 4095])
                i += 2
    return bytes(out[:size])


def unpack(data):
    """The loader's LZ format: literal runs and copies within a 1040 byte window."""
    window, at, out, i = bytearray(0x410), 0, bytearray(), 0
    while i < len(data):
        if data[i] & 1:
            word = data[i] | data[i + 1] << 8
            i += 2
            source, length = (at - (word >> 5)) % 0x410, (word & 0x1E) >> 1
            for k in range(length):
                window[(at + k) % 0x410] = window[(source + k) % 0x410]
        else:
            length = data[i] >> 1
            for k in range(length):
                window[(at + k) % 0x410] = data[i + 1 + k]
            i += 1 + length
        out += bytes(window[(at + k) % 0x410] for k in range(length))
        at = (at + length) % 0x410
    return bytes(out)


def driver_86(loader):
    """The loader's table of far pointers bounds the packed header and body."""
    header = struct.unpack_from("<H", loader, 8)[0] * 16
    body_start, header_start, header_end = (
        header + segment * 16 + offset
        for offset, segment in (struct.unpack_from("<2H", loader, header + 0x85F + 4 * n) for n in range(3)))
    return unpack(loader[header_start:header_end]) + unpack(loader[body_start:header_start])


def main(update, output):
    with open(update, "rb") as handle:
        archive = handle.read()
    driver = driver_86(expand(lha_member(archive, b"avsdrv.sy_")))
    if hashlib.md5(driver).hexdigest() != DRIVER_MD5:
        sys.exit("%s is not the MS-DOS 6.2 update this expects" % update)
    with open(output, "wb") as handle:
        handle.write(driver)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
