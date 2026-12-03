#!/usr/bin/env python3
"""Convert a binary P6 PPM (the format QEMU's screendump writes) into a PNG.

The runtime only needs the standard library: the pixels are already RGB, and a
PNG is a zlib stream of scanlines with a filter byte in front of each row.
"""
import struct
import sys
import zlib


def read_ppm(path):
    data = open(path, "rb").read()
    tokens = []
    index = 0
    while len(tokens) < 4:
        while index < len(data) and data[index:index + 1].isspace():
            index += 1
        if data[index:index + 1] == b"#":
            while index < len(data) and data[index:index + 1] != b"\n":
                index += 1
            continue
        start = index
        while index < len(data) and not data[index:index + 1].isspace():
            index += 1
        tokens.append(data[start:index])
    index += 1
    if tokens[0] != b"P6":
        raise SystemExit("%s is not a P6 PPM" % path)
    width = int(tokens[1])
    height = int(tokens[2])
    if int(tokens[3]) != 255:
        raise SystemExit("%s does not use 8-bit samples" % path)
    pixels = data[index:index + width * height * 3]
    if len(pixels) != width * height * 3:
        raise SystemExit("%s is truncated" % path)
    return width, height, pixels


def chunk(kind, payload):
    return (struct.pack(">I", len(payload)) + kind + payload +
            struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF))


def write_png(path, width, height, pixels):
    raw = bytearray()
    stride = width * 3
    for y in range(height):
        raw.append(0)
        raw.extend(pixels[y * stride:(y + 1) * stride])
    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    open(path, "wb").write(png)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: ppm-to-png.py <in.ppm> <out.png>")
    width, height, pixels = read_ppm(sys.argv[1])
    write_png(sys.argv[2], width, height, pixels)
    print("wrote %s (%dx%d)" % (sys.argv[2], width, height))
