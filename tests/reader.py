#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""plainview-codec: what is read, what is saved, and what bad files do to it."""
import os
import random
import struct
import sys
import tempfile
import zlib

from client import (ANIMATED, CODEC, DAMAGED, FAILED, FILE, MORE, OPAQUE, OTHER, PIXELS, WHOLE, Codec, save, view)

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

for fill in b"", b"\xff", b"\xff\xff\xff":     # allowed before every part of a JPEG
    path = write("fill.jpg", data[:2] + fill + b"\xff\xe1" + struct.pack(">H", len(marker) + 2) + marker + data[2:])
    r = save(path, "jpeg", 0, 0, 48, 48)
    want = flat(by_hand(by_hand(rows, 0, 0, W, H, 0, 1), 0, 0, 48, 48, 0, 0))
    check("the right part of it", worst(pixels(view(write("b.jpg", r.data))), want) <= (2 if lossless else 8), fill)

# --- what would be lost if the original was replaced ---
tail = b"\0\0\0\x18ftypmp42" + b"VIDEO" * 2000
for what, end, more in ("nothing", b"", 0), ("filled up", bytes(9000), 0), ("a video", tail, MORE), ("a JPEG", data * 9, MORE):
    r = view(write("behind.jpg", data + end))
    check("behind the picture: " + what, r.kind == PIXELS and r.flags & MORE == more and not r.flags & DAMAGED, r.flags)
small = b"JFXX\0\x10\xff\xd8\xff" + b"PREVIEW" * 9 + b"\xff\xd9"
path = write("jfxx.jpg", data[:20] + b"\xff\xe0" + struct.pack(">H", len(small) + 2) + small + data[20:])
check("another kind of preview is left out", b"PREVIEW" not in save(path, "jpeg", 0, 0, 48, 48).data)
with open(photo, "rb") as f:
    check("a PNG with a wrong name", view(write("photo.jpg", f.read())).flags & OTHER)
check("a right name", not view(photo).flags & OTHER and not view(jpeg).flags & OTHER)
line, colors = bytes([W, 200, 0, 0]), b"".join(bytes([i, i, i, 0]) for i in range(256))
packed = line * H + b"\0\1"
head = (b"BM" + struct.pack("<I2HI", 0, 0, 0, 54 + 1024) +
        struct.pack("<3I2H6I", 40, W, H, 1, 8, 1, len(packed), 0, 0, 256, 0) + colors)
for what, body, flag in ("whole", packed, 0), ("no end mark", line * H, 0), ("half", line * (H // 2), DAMAGED):
    check("packed BMP: " + what, view(write("rle.bmp", head + body)).flags & DAMAGED == flag)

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


def numbers(data):
    """the rows of a 16 bit PNG, exactly"""
    body, all_data = dict(chunks(data)), b"".join(d for k, d in chunks(data) if k == b"IDAT")
    w, h, depth, color = struct.unpack(">2I2B", body[b"IHDR"][:10])
    check("16 bits", depth == 16, depth)
    step = {0: 2, 2: 6, 4: 4, 6: 8}[color]
    packed, last, rows, n = zlib.decompress(all_data), bytes(w * step), [], w * step + 1
    for y in range(h):
        kind, row = packed[y * n], bytearray(packed[y * n + 1:(y + 1) * n])
        for i in range(len(row)):
            a, b, c = row[i - step] if i >= step else 0, last[i], last[i - step] if i >= step else 0
            p = a + b - c
            row[i] = row[i] + (0, a, b, (a + b) // 2, min((abs(p - a), 0, a), (abs(p - b), 1, b),
                                                         (abs(p - c), 2, c))[2])[kind] & 255
        last = bytes(row)
        rows.append(struct.unpack(f">{w * step // 2}H", last))
    return rows


gray = [[x * 680 + y * 7 + 3 for x in range(W)] for y in range(H)]
curve = b"curv" + bytes(4) + struct.pack(">IH", 1, 0x1cd) + bytes(2)     # gamma 1.8
white = b"XYZ " + bytes(4) + struct.pack(">3I", 0xf6d6, 0x10000, 0xd32d)
icc = (struct.pack(">I4sI", 128 + 28 + 36, bytes(4), 0x02100000) + b"mntrGRAYXYZ " + bytes(12) + b"acsp" + bytes(28) +
       struct.pack(">3I", 0xf6d6, 0x10000, 0xd32d) + bytes(48) + struct.pack(">I", 2) +
       b"kTRC" + struct.pack(">2I", 156, 16) + b"wtpt" + struct.pack(">2I", 172, 20) + curve + white)
path = write("gray.png", png([struct.pack(f">{W}H", *row) for row in gray], W, 16, 0,
                             chunk(b"iCCP", b"gray\0\0" + zlib.compress(icc))))
r = view(path)
check("a profile for gray counts", abs(r.pixel(48, 0)[1] - round(255 * ((gray[0][48] / 65535) ** 1.8 * 1.055 ** 2.4) ** (1 / 2.4)
                                                                 - 14)) <= 3, r.pixel(48, 0))
r = save(path, "png")
check("gray stays gray", dict(chunks(r.data))[b"IHDR"][9] == 0 and numbers(r.data) == [tuple(row) for row in gray])
check("and keeps its profile", zlib.decompress(dict(chunks(r.data))[b"iCCP"].split(b"\0", 2)[2]) == icc)
for kind in "tiff", "jxl":
    if kind not in missing:
        r = save(write("gray." + kind, save(path, kind).data), "png")
        check("also as " + kind, numbers(r.data) == [tuple(row) for row in gray])
        check("with the profile", b"iCCP" in dict(chunks(r.data)), kind)
if "avif" not in missing:     # it only stores colors: then the gray has to become sRGB, not 8 bits
    r = save(write("gray.avif", save(path, "avif").data), "png")
    check("16 bits as AVIF", any(v % 257 for v in numbers(r.data)[9]))


# --- the many ways to put 16 bits into a TIFF ---
def tiff(blocks, w, h, kind, samples, *more, bits=16):
    tags = [(256, 4, w), (257, 4, h), (258, 3, bits), (259, 3, 1), (262, 3, kind), (277, 3, samples), *more]
    tags = {t[0]: t[1:] for t in tags}
    tags[324 if 322 in tags else 273] = (4, *[0] * len(blocks))
    tags[325 if 322 in tags else 279] = (4, *map(len, blocks))
    tags[258] = (3, *[bits] * samples)
    at = 8 + 2 + 12 * len(tags) + 4
    extra = sum(len(v[1:]) * (2 if v[0] == 3 else 4) for v in tags.values()) + 4 * len(tags)
    offsets, place = [], at + extra
    for b in blocks:
        offsets.append(place)
        place += len(b)
    tags[324 if 322 in tags else 273] = (4, *offsets)
    table, far = b"", b""
    for tag in sorted(tags):
        kind_of, *values = tags[tag]
        body = struct.pack(f"<{len(values)}{'H' if kind_of == 3 else 'I'}", *values)
        if len(body) > 4:
            table += struct.pack("<2HII", tag, kind_of, len(values), at + len(far))
            far += body + bytes(-len(body) % 4)
        else:
            table += struct.pack("<2HI", tag, kind_of, len(values)) + body.ljust(4, b"\0")
    return b"II*\0\x08\0\0\0" + struct.pack("<H", len(tags)) + table + bytes(4) + far.ljust(extra, b"\0") + b"".join(blocks)


def tiles(rows, side=32):
    for y in range(0, H, side):
        for x in range(0, W, side):
            yield b"".join(struct.pack(f"<{side * len(rows[0][0])}H", *flat(row[x:x + side])) for row in rows[y:y + side])


pack = lambda rows: [struct.pack(f"<{len(row) * len(row[0])}H", *flat(row)) for row in rows]
one = lambda c: [[(p[c],) for p in row] for row in deep]
SEPARATE, ROW, TILE = (284, 3, 2), (278, 4, 1), ((322, 3, 32), (323, 3, 32))
glassy = [[(*p, 65535 if x % 2 else 30000) for x, p in enumerate(row)] for row in deep]
times = [[(*((c * a + 32767) // 65535 for c in p), a) for *p, a in row] for row in glassy]
if "tiff" not in missing:
    for what, file, want, off in (
            ("strips", tiff(pack(deep), W, H, 2, 3, ROW), deep, 0),
            ("planes", tiff(sum((pack(one(c)) for c in range(3)), []), W, H, 2, 3, ROW, SEPARATE), deep, 0),
            ("tiles", tiff([*tiles(deep)], W, H, 2, 3, *TILE), deep, 0),
            ("tiles in planes", tiff(sum(([*tiles(one(c))] for c in range(3)), []), W, H, 2, 3, *TILE, SEPARATE), deep, 0),
            ("alpha", tiff(pack(glassy), W, H, 2, 4, ROW, (338, 3, 2)), glassy, 0),
            ("alpha multiplied in", tiff(pack(times), W, H, 2, 4, ROW, (338, 3, 1)), glassy, 2),
            ("white is 0", tiff([struct.pack(f"<{W}H", *(65535 - v for v in row)) for row in gray], W, H, 0, 1, ROW),
             [[(v,) for v in row] for row in gray], 0)):
        path = write("layout.tif", file)
        r = view(path)
        check("opens " + what, r.kind == PIXELS and not r.flags & (MORE | DAMAGED | OTHER), r.text, r.flags)
        new = numbers(save(path, "png").data)
        check("keeps every bit: " + what, max(abs(a - b) for x, y in zip(new, want) for a, b in zip(x, flat(y))) <= off)
    five = [[(*p, 1, 2) for p in row] for row in deep]
    for what, file in (("more channels", tiff(pack(five), W, H, 2, 5, ROW, (338, 3, 2, 0))),
                       ("inks", tiff([bytes(4 * W)] * H, W, H, 5, 4, ROW, bits=8)),
                       ("another image inside", tiff(pack(deep), W, H, 2, 3, ROW, (330, 4, 8)))):
        r = view(write("layout.tif", file))
        check("would be lost: " + what, r.kind != PIXELS or r.flags & MORE, r.flags)
    whole = tiff([bytes([200, 150, 100] * W)] * H, W, H, 2, 3, ROW, bits=8)
    check("whole", not view(write("half.tif", whole)).flags & DAMAGED)
    r = view(write("half.tif", whole[:len(whole) // 2]))
    check("half a TIFF is damaged", r.flags & DAMAGED and r.pixel(5, 5)[1:] == (200, 150, 100), r.flags)

# --- colors that are only named, for bright screens ---
for kind, bits in ("avif", 10), ("heic", 10):
    if kind in missing:
        continue
    data = save(write("deep.png", raw), kind).data
    at = data.find(b"nclx")
    if at < 0:
        continue
    r = save(write("hdr." + kind, data[:at + 4] + struct.pack(">2H", 9, 16) + data[at + 8:]), kind, 0, 0, 40, 40)
    at = r.data.find(b"nclx")
    check("the brightness curve stays: " + kind, at > 0 and r.data[at + 4:at + 8] == struct.pack(">2H", 9, 16), r.data[at:at + 9])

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
