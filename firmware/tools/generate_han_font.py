"""Build a compact, sorted GB2312 16x16 OLED bitmap from an OFL font.

Format: b'H16F', count u16 LE, then count codepoints u16 LE, then
count 32-byte glyphs (two bytes per row, high bit is the left pixel).
"""

from pathlib import Path
import argparse
import struct

from PIL import Image, ImageDraw, ImageFont


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--font", type=Path,
                        default=Path(r"C:\Windows\Fonts\NotoSansSC-VF.ttf"))
    args = parser.parse_args()
    output = Path(__file__).resolve().parents[1] / "main" / "han16.bin"
    font = ImageFont.truetype(str(args.font), 16)
    characters = set()
    characters.update(range(32, 127))
    for lead in range(0xA1, 0xF8):
        for trail in range(0xA1, 0xFF):
            char = bytes((lead, trail)).decode("gb2312", "ignore")
            if len(char) == 1 and ord(char) >= 128:
                characters.add(ord(char))
    # Useful punctuation not present in strict GB2312.
    characters.update(map(ord, "—…·【】『』「」￥"))
    ordered = sorted(characters)
    assert len(ordered) < 65536 and max(ordered) < 65536
    data = bytearray(b"H16F" + struct.pack("<H", len(ordered)))
    data.extend(struct.pack(f"<{len(ordered)}H", *ordered))
    for codepoint in ordered:
        glyph = Image.new("L", (16, 16), 0)
        draw = ImageDraw.Draw(glyph)
        bbox = draw.textbbox((0, 0), chr(codepoint), font=font)
        x = (16 - (bbox[2] - bbox[0])) // 2 - bbox[0]
        y = (16 - (bbox[3] - bbox[1])) // 2 - bbox[1]
        draw.text((x, y), chr(codepoint), font=font, fill=255)
        for row in range(16):
            bits = sum(1 << (15 - col)
                       for col in range(16) if glyph.getpixel((col, row)) >= 110)
            data.extend(struct.pack(">H", bits))
    output.write_bytes(data)
    print(f"{len(ordered)} glyphs, {len(data)} bytes: {output}")


if __name__ == "__main__":
    main()
