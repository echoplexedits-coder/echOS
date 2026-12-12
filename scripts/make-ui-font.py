#!/usr/bin/env python3
"""Rebuild the EchOS UI atlas from the OFL sources using Pillow.

Run from the project root. Only the generated 4-bit coverage data is
needed for a normal build. The font licence is in user/assets/OFL.txt.
"""
from pathlib import Path
import sys

from PIL import Image, ImageDraw, ImageFont

root = Path(sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/truetype/liberation")
atlas = bytearray()
for face, size, width, height in [
    ("Sans-Regular", 14, 18, 18),
    ("Sans-Bold", 14, 18, 18),
    ("Sans-Bold", 20, 24, 24),
    ("Mono-Regular", 13, 12, 18),
]:
    # Supersample for consistent curves at small sizes, with an integral
    # baseline and advance so neighbouring labels stay aligned.
    font = ImageFont.truetype(str(root / f"Liberation{face}.ttf"), size * 4)
    for code in range(32, 127):
        char = chr(code)
        image = Image.new("L", (width * 4, height * 4))
        ImageDraw.Draw(image).text((4, height * 2 + size * 3 // 2), char,
                                   font=font, fill=255, anchor="ls")
        coverage = image.resize((width, height), Image.Resampling.LANCZOS).tobytes()
        atlas.append(round(font.getlength(char) / 4))
        for a, b in zip(coverage[::2], coverage[1::2]):
            atlas.append((round(a / 17) << 4) | round(b / 17))

Path("user/assets/ui-font.bin").write_bytes(atlas)
