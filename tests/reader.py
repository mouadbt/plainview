#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""plainview-codec: what is read, what is saved, and what bad files do to it."""
import os
import random
import struct
import sys
import tempfile
import zlib

from client import (ANIMATED, CODEC, DAMAGED, FAILED, FILE, OPAQUE, PIXELS, WHOLE, Codec, save, view)

checks = 0
folder = tempfile.mkdtemp(prefix="plainview-test-")
rnd = random.Random(7)


def check(what, ok, *more):
    global checks
    checks += 1
    if not ok:
        sys.exit(f"FAILED: {what} {more or ''}")


def write(name, data):
    path = os.path.join(folder, name)
    with open(path, "wb") as f:
        f.write(data)
    return path


def chunk(kind, data):
    body = kind + data
    return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))


def png(rows, w, depth, color, *extra):
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", w, len(rows), depth, color, 0, 0, 0)) +
            b"".join(extra) + chunk(b"IDAT", zlib.compress(b"".join(b"\0" + r for r in rows))) +
            chunk(b"IEND", b""))


def chunks(data):
    at = 8
    while at < len(data):
        n, kind = struct.unpack_from(">I4s", data, at)
        yield kind, data[at + 8:at + 8 + n]
        at += 12 + n


def pixels(r):
    return [r.pixel(x, y)[1:] for y in range(r.h) for x in range(r.w)]


def worst(a, b):
    return max(abs(p - q) for x, y in zip(a, b) for p, q in zip(x, y))


# a smooth picture, no two corners alike
W, H = 96, 64
SMOOTH = [[(x * 255 // 95, y * 255 // 63, (x + y) * 255 // 158) for x in range(W)] for y in range(H)]
photo = write("photo.png", png([b"".join(map(bytes, row)) for row in SMOOTH], W, 8, 2))
flat = lambda rows: [p for row in rows for p in row]
r = view(photo)
check("reads a PNG", r.kind == PIXELS and r.flags == WHOLE | OPAQUE and pixels(r) == flat(SMOOTH))


# --- every turn, with and without a crop, against doing it by hand ---

def by_hand(rows, x, y, w, h, mirror, quarter):
    rows = [row[x:x + w] for row in rows[y:y + h]]
    if mirror:
        rows = [row[::-1] for row in rows]
    for _ in range(quarter):
        rows = [list(row) for row in zip(*rows[::-1])]
    return rows


for mirror in 0, 1:
    for quarter in range(4):
        for crop in (0, 0, W, H), (5, 7, 41, 33), (95, 0, 1, 64):
            r = save(photo, "png", *crop, mirror, quarter)
            check("saves", r.kind == FILE, r.text)
            new = view(write("new.png", r.data))
            want = by_hand(SMOOTH, *crop, mirror, quarter)
            check("turn and crop", (new.w, new.h) == (len(want[0]), len(want)) and
                  pixels(new) == flat(want), mirror, quarter, crop)
r = save(photo, "png", 90, 0, 41, 33)
check("a crop outside of the image is refused", r.kind == FAILED)

# --- every format we write ---
missing = []
for kind, ext, most in (("jpeg", "jpg", 8), ("png", "png", 0), ("webp", "webp", 12), ("avif", "avif", 12),
                        ("heic", "heic", 12), ("tiff", "tiff", 0), ("bmp", "bmp", 0), ("jxl", "jxl", 10)):
    r = save(photo, kind, 8, 0, 64, 48, 0, 1)
    if r.kind == FAILED and "can't write" in r.text:
        missing.append(kind)
        continue
    check("saves as " + kind, r.kind == FILE, r.text)
    path = write("s." + ext, r.data)
    new = view(path)
    check("opens it again", new and new.kind == PIXELS and not new.flags & DAMAGED, kind)
    off = worst(pixels(new), flat(by_hand(SMOOTH, 8, 0, 64, 48, 0, 1)))
    check("looks the same", (new.w, new.h) == (48, 64) and off <= most, kind, off)
    small = view(path, 24, 24)
    check("smaller for a small screen", max(small.w, small.h) <= 48 and (small.width, small.height) == (48, 64), kind)

# --- a JPEG between its squares: not one of them is compressed again (that takes libturbojpeg) ---
with open(CODEC, "rb") as f:
    lossless = b"libturbojpeg" in f.read()
r = save(photo, "jpeg", 0, 0, W, H)
jpeg = write("a.jpg", r.data)
before = view(jpeg)
rows = [pixels(before)[y * W:(y + 1) * W] for y in range(H)]
for crop, mirror, quarter in (((0, 0, W, H), 0, 1), ((0, 0, W, H), 1, 2), ((16, 16, 40, 30), 0, 0), ((8, 8, 64, 48), 0, 3)):
    after = view(write("b.jpg", save(jpeg, "jpeg", *crop, mirror, quarter).data))
    off = worst(pixels(after), flat(by_hand(rows, *crop, mirror, quarter)))
    check("JPEG without a loss", off <= (2 if lossless else 8), crop, mirror, quarter, off)	# reading them turned rounds differently
path = jpeg
for _ in range(4):
    path = write("round.jpg", save(path, "jpeg", 0, 0, 0, 0, 0, 1).data)
off = worst(pixels(view(path)), pixels(before))
check("four turns are none", off <= (0 if lossless else 8), off)

# --- photo details: rotation, place kept, preview gone ---
preview = b"\xff\xd8\xff" + b"PREVIEW" * 9
first = (struct.pack("<H", 3) + struct.pack("<HHI4s", 0x010f, 2, 4, b"Cam\0") +
         struct.pack("<HHIHH", 0x0112, 3, 1, 6, 0) + struct.pack("<HHII", 0x8769, 4, 1, 100))
second = struct.pack("<H", 2) + struct.pack("<HHII", 0x0201, 4, 1, 200) + struct.pack("<HHII", 0x0202, 4, 1, len(preview))
exif = bytearray(300)
exif[0:8] = b"II*\0\x08\0\0\0"
exif[8:8 + len(first) + 4] = first + struct.pack("<I", 150)
exif[100:130] = struct.pack("<H", 2) + struct.pack("<HHII", 0xa002, 4, 1, W) + struct.pack("<HHII", 0xa003, 4, 1, H) + bytes(4)
exif[150:150 + len(second)] = second
exif[200:200 + len(preview)] = preview
marker = b"Exif\0\0" + bytes(exif)
with open(jpeg, "rb") as f:
    data = f.read()
turned = write("turned.jpg", data[:2] + b"\xff\xe1" + struct.pack(">H", len(marker) + 2) + marker + data[2:])
r = view(turned)
check("a photo is shown upright", (r.w, r.h) == (H, W) and pixels(r) == flat(by_hand(rows, 0, 0, W, H, 0, 1)))
for name, kind, crop, more in (("lossless", "jpeg", (0, 0, H, W), 1), ("jpeg", "jpeg", (3, 3, 50, 50), 0),
                               ("webp", "webp", (0, 0, H, W), 1), ("png", "png", (0, 0, H, W), 1),
                               ("avif", "avif", (0, 0, H, W), 1), ("heic", "heic", (0, 0, H, W), 1),
                               ("jxl", "jxl", (0, 0, H, W), 1)):
    if kind in missing:
        continue
    r = save(turned, kind, *crop, 0, more)
    check("saves the photo", r.kind == FILE, name, r.text)
    new = view(write("c." + kind.replace("jpeg", "jpg"), r.data))
    size = crop[2:] if not more else crop[3:1:-1]
    check("not turned twice", (new.w, new.h) == size, name, new.w, new.h, size)
    check("no old preview left", b"PREVIEW" not in r.data, name)
    check("the camera is still known", b"Cam\0" in r.data, name)

# --- 16 bits and color profiles ---
deep = [[(x * 680 + 3, y * 1000 + 5, 40000) for x in range(W)] for y in range(H)]
profile = zlib.compress(b"not a real profile, but it has to be carried along")
raw = png([b"".join(struct.pack(">3H", *p) for p in row) for row in deep], W, 16, 2)
r = save(write("deep.png", raw), "png", 0, 0, 10, 10)
body = dict(chunks(r.data))
check("16 bits stay 16 bits", body[b"IHDR"][8] == 16)
if "tiff" not in missing:
    r = save(write("deep.tiff", save(write("deep.png", raw), "tiff").data), "png")
    check("also through a TIFF", dict(chunks(r.data))[b"IHDR"][8] == 16)

# --- see-through pixels ---
rgba = [[(200, 100, 50, x * 255 // 95) for x in range(W)] for y in range(H)]
glass = write("glass.png", png([b"".join(map(bytes, row)) for row in rgba], W, 8, 6))
r = view(glass)
check("alpha", not r.flags & OPAQUE and r.pixel(0, 0) == (0, 0, 0, 0) and r.pixel(95, 0) == (255, 200, 100, 50))
new = view(write("d.png", save(glass, "png", 0, 0, W, H, 1, 0).data))
check("alpha is saved", new.pixel(0, 0) == (255, 200, 100, 50) and new.pixel(95, 0)[0] == 0)
r = view(write("d.jpg", save(glass, "jpeg").data))
check("JPEG gets white behind it", min(r.pixel(1, 5)[1:]) > 245)

# --- animation ---
def frame(color):
    lzw = bytes([2, 2, 0x44 | color, 0x01, 0])   # clear, one pixel, end
    return b"\x21\xf9\x04\x00\x05\x00\x00\x00" + b"\x2c" + struct.pack("<4HB", 0, 0, 1, 1, 0) + lzw


gif = write("e.gif", b"GIF89a" + struct.pack("<2H3B", 1, 1, 0x80, 0, 0) + bytes([255, 0, 0, 0, 0, 255]) +
            frame(0) + frame(8) + b"\x3b")
c = Codec(gif, "view", "gif", 0, 0)
r = c.reply()
check("an animation", r.kind == PIXELS and r.flags & ANIMATED and r.delay == 50, r.kind, r.text)
seen = [r.pixel(0, 0)]
for _ in range(3):
    c.ask(1)
    seen.append(c.reply().pixel(0, 0))
check("goes round", seen[0] == seen[2] != seen[1] == seen[3], seen)
c.close()

# --- bad files: an answer or nothing, but always an end ---
bad = {"empty": b"", "one byte": b"\xff", "text": b"hello " * 50, "zeros": bytes(5000), "noise": rnd.randbytes(5000)}
for what, data in bad.items():
    for ext in "png", "jpg", "svg", "tga", "ico":
        r = view(write("bad." + ext, data))
        check("refuses " + what, r and r.kind == FAILED, ext)
huge = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", 0x7fffffff, 0x7fffffff, 8, 6, 0, 0, 0))
r = view(write("huge.png", huge + chunk(b"IEND", b"")))
check("refuses a giant", r and r.kind == FAILED)
for ext in "png", "jpg", "webp", "avif", "heic", "tiff", "bmp", "jxl", "gif":
    path = os.path.join(folder, ("s." if ext != "gif" else "e.") + ext)
    if not os.path.exists(path):
        continue
    with open(path, "rb") as f:
        good = f.read()
    for i in range(12):
        data = bytearray(good)
        if i < 5:
            data = data[:len(data) * (i + 1) // 6]
        else:
            for _ in range(8):
                data[rnd.randrange(len(data))] = rnd.randrange(256)
        c = Codec(write("cut." + ext, bytes(data)), "view", ext, 0, 0)
        r = c.reply()
        check("survives damage", r and r.kind in (PIXELS, FAILED), ext, i)
        c.close()

for name in os.listdir(folder):
    os.unlink(os.path.join(folder, name))
os.rmdir(folder)
print(f"reader: {checks} checks passed" + (f"; can't write {', '.join(missing)} here" if missing else ""))
