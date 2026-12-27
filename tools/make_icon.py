#!/usr/bin/env python3
"""Draw the CostTrace icon and build costtrace.ico.

A flat stopwatch: dark ring, pale face, one red hand. No gradients, no shadow,
no text, so it still reads at 16x16. Each size is drawn at its own scale rather
than resized from the 256, so the small ones stay crisp.

    python3 tools/make_icon.py

Writes assets/costtrace.ico, assets/icon-<size>.png and assets/icon-preview.png.
"""
import os
import struct
import sys

from PIL import Image, ImageDraw

SIZES = [16, 32, 48, 64, 128, 256]

RING = (38, 48, 61, 255)        # dark slate
FACE = (247, 249, 251, 255)     # near white
HAND = (200, 57, 27, 255)       # brick red
SS = 8                          # supersample factor

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(HERE, "assets")


def draw(size):
    """Draw one icon at `size` pixels, on a transparent background.

    Small sizes get a thicker ring, a fatter hand and a wider stem, because at
    16 px a shape drawn to the 256 proportions disappears.
    """
    n = size * SS
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)

    def u(v):
        return v * n / 256.0

    if size <= 16:
        inner, hand_w, hand_dx, hand_dy, dot, stem_w, cap_w = 58, 24, 48, 56, 14, 26, 40
    elif size <= 32:
        inner, hand_w, hand_dx, hand_dy, dot, stem_w, cap_w = 64, 19, 46, 54, 12, 24, 36
    else:
        inner, hand_w, hand_dx, hand_dy, dot, stem_w, cap_w = 74, 15, 44, 52, 11, 20, 30

    cx, cy = u(128), u(144)

    # ring
    d.ellipse([cx - u(108), cy - u(108), cx + u(108), cy + u(108)], fill=RING)
    d.ellipse([cx - u(inner), cy - u(inner), cx + u(inner), cy + u(inner)], fill=FACE)

    # stem: a neck and a wider crown, sitting on the ring
    d.rectangle([cx - u(stem_w), cy - u(126), cx + u(stem_w), cy - u(100)], fill=RING)
    d.rectangle([cx - u(cap_w), cy - u(148), cx + u(cap_w), cy - u(122)], fill=RING)

    # hand, pointing at one o'clock, with the hub on top of it
    d.line([cx, cy, cx + u(hand_dx), cy - u(hand_dy)], fill=HAND, width=int(u(hand_w)))
    d.ellipse([cx - u(dot), cy - u(dot), cx + u(dot), cy + u(dot)], fill=RING)

    return img.resize((size, size), Image.LANCZOS)


def dib_bytes(img):
    """A 32-bit bottom-up DIB plus its AND mask, the format an .ico entry wants."""
    w, h = img.size
    px = img.load()
    rows = []
    for y in range(h - 1, -1, -1):
        row = bytearray()
        for x in range(w):
            r, g, b, a = px[x, y]
            row += bytes((b, g, r, a))
        rows.append(bytes(row))
    xor = b"".join(rows)
    and_mask = b"\x00" * (((w + 31) // 32) * 4 * h)
    header = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, len(xor) + len(and_mask), 0, 0, 0, 0)
    return header + xor + and_mask


def png_bytes(img):
    import io
    buf = io.BytesIO()
    img.save(buf, format="PNG", optimize=True)
    return buf.getvalue()


def write_ico(path, images):
    entries = []
    payload = b""
    offset = 6 + 16 * len(images)
    for img in images:
        data = png_bytes(img) if img.size[0] >= 256 else dib_bytes(img)
        w = 0 if img.size[0] >= 256 else img.size[0]
        h = 0 if img.size[1] >= 256 else img.size[1]
        entries.append(struct.pack("<BBBBHHII", w, h, 0, 0, 1, 32, len(data), offset))
        offset += len(data)
        payload += data
    with open(path, "wb") as f:
        f.write(struct.pack("<HHH", 0, 1, len(images)))
        for e in entries:
            f.write(e)
        f.write(payload)


def preview(images):
    """16, 32 and 256 side by side, at their real size, on a neutral panel."""
    pad, gap = 20, 28
    small = [im for im in images if im.size[0] in (16, 32)]
    big = [im for im in images if im.size[0] == 256][0]
    w = pad * 2 + sum(im.size[0] for im in small) + gap * len(small) + gap * 2 + big.size[0]
    h = pad * 2 + max(big.size[0], 64)
    canvas = Image.new("RGBA", (w, h), (238, 238, 238, 255))
    x = pad
    for im in small:
        canvas.alpha_composite(im, (x, pad))
        x += im.size[0] + gap
    canvas.alpha_composite(big, (x + gap, pad))
    canvas.convert("RGB").save(os.path.join(OUT, "icon-preview.png"))


def main():
    os.makedirs(OUT, exist_ok=True)
    images = [draw(s) for s in SIZES]
    for im in images:
        im.save(os.path.join(OUT, "icon-%d.png" % im.size[0]))
    write_ico(os.path.join(OUT, "costtrace.ico"), images)
    preview(images)
    print("wrote %s/costtrace.ico (%s)" % (OUT, ", ".join(str(i.size[0]) for i in images)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
