#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The whole program, with real mouse and key events, on a screen nobody sees."""
import hashlib
import os
import shutil
import struct
import sys
import time
import zlib

import client
import drive

checks = 0


def check(what, ok, *more):
    global checks
    checks += 1
    if not ok:
        sys.exit(f"FAILED: {what} {more or ''}")


def png(path, w, h, pixel):
    """pixel(x, y): r, g, b"""
    rows = b"".join(b"\0" + b"".join(bytes(pixel(x, y)) for x in range(w)) for y in range(h))

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", w, h, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def wait_for(what, test, seconds=8):
    end = time.time() + seconds
    while time.time() < end:
        if test():
            return
        time.sleep(.05)
    check(what, False)


screen = drive.Screen(int(sys.argv[1]) if len(sys.argv) > 1 else 97)
home = screen.home
photos = home + "/photos"
os.makedirs(photos)
SIZE = 640, 480
png(f"{photos}/b 2.png", *SIZE, lambda x, y: (x * 255 // 640, y * 255 // 480, 90))
shutil.copy(f"{photos}/b 2.png", f"{photos}/b 10.png")
png(f"{photos}/A.png", 60, 40, lambda x, y: (x * 4, y * 6, 0))
for name in ("notes.txt", "c.gif"):
    with open(f"{photos}/{name}", "w") as f:
        f.write("not an image")
first = digest(f"{photos}/b 2.png")
now = lambda: sorted(n for n in os.listdir(photos))
before = now()

# one file: through its folder, sorted like a person would
app = drive.App(screen, f"{photos}/b 2.png")
check("the title is the name", app.title() == "b 2.png", app.title())
order = []
for _ in range(4):
    app.key("Right", wait=.25)
    order.append(app.title())
check("order of the folder", order == ["b 10.png", "c.gif", "A.png", "b 2.png"], order)
app.key("Left", wait=.25)
check("back", app.title() == "A.png")
app.key("Right", wait=.25)

# the crop bar at 1000 x 700; the numbers are the middle of its buttons
app.size(1000, 700)
y, DONE, CANCEL, SQUARE = 656, 779, 220, 442
app.key("c", wait=.6)
app.click(SQUARE, y)
app.click(DONE, y)
app.click(DONE, y, wait=.2)     # a second click keeps the list open
app.click(5, 5)                 # beside it: back to the crop
app.click(DONE, y)
app.click(700, 555)             # Save as copy
wait_for("a copy", lambda: "b 2-edited.png" in now())
copy = client.view(f"{photos}/b 2-edited.png")
check("the copy is the square in the middle", (copy.width, copy.height) == (480, 480), copy.width)
source = client.view(f"{photos}/b 2.png")
check("with the right pixels", all(copy.pixel(x, z) == source.pixel(x + 80, z)
                                   for x in (0, 17, 479) for z in (0, 200, 479)))
check("the original is as it was", digest(f"{photos}/b 2.png") == first)
check("the title says it is saved", app.title() == "b 2.png", app.title())

# undo, turn, a second copy
app.key("z", drive.CTRL)
app.key("r")
check("the title says it is not saved", app.title() == "b 2.png *")
app.key("s", drive.CTRL)
wait_for("a second copy", lambda: "b 2-edited-2.png" in now())
copy = client.view(f"{photos}/b 2-edited-2.png")
check("turned to the right", (copy.width, copy.height) == (480, 640) and
      copy.pixel(479, 0) == source.pixel(0, 0) and copy.pixel(0, 0) == source.pixel(0, 479))

# drag the lower right corner of the box, then replace the original
app.key("z", drive.CTRL)
app.key("c", wait=.6)
k = min((1000 - 48) / 640, (700 - 24 - 96) / 480, 8)
right, low = 500 + 320 * k, (700 + 24 - 96) / 2 + 240 * k
app.mouse("move", right, low)
check("a special pointer on the corner", app.state()[4])
app.mouse("press", right, low)
app.mouse("move", right - 100 * k, low - 80 * k, state=drive.BUTTON1)
app.mouse("release", right - 100 * k, low - 80 * k, state=drive.BUTTON1)
app.key("Return", wait=.3)
app.key("r")
trash = home + "/data/Trash/files/b 2.png"
wait_for("the original in the trash", lambda: os.path.exists(trash))
wait_for("the new one in its place", lambda: digest(f"{photos}/b 2.png") != first)
check("nothing is lost", digest(trash) == first)
new = client.view(f"{photos}/b 2.png")
check("the new one is what was in the box", (new.width, new.height) == (540, 400), new.width, new.height)
check("no other files", now() == sorted(before + ["b 2-edited.png", "b 2-edited-2.png"]), now())
time.sleep(.5)
check("the new one has no edits", app.title() == "b 2.png", app.title())

# edits are not lost by closing
app.key("h")
app.key("q", wait=.2)
check("a warning first", app.process.poll() is None and app.state()[1])
app.key("z", drive.CTRL)
app.key("q", wait=.5)
check("then it closes", app.process.poll() == 0, app.process.poll())
check("without a word", app.stderr() in ("", "Can't open c.gif: " + app.stderr()[18:]), app.stderr())
app.close()

# what another program gets from the clipboard, also after the window is closed
app = drive.App(screen, f"{photos}/A.png")
app.key("r")
app.key("c", drive.CTRL, wait=.5)
app.do("paste", home + "/pasted.png")
new, old = client.view(home + "/pasted.png"), client.view(f"{photos}/A.png")
check("the clipboard has the turned image", (new.width, new.height) == (40, 60) and
      all(new.pixel(39 - y, x) == old.pixel(x, y) for x in range(60) for y in range(40)))
app.key("z", drive.CTRL)
app.key("q", wait=.4)
check("gone from the screen, not from the clipboard", app.process.poll() is None and not app.state()[1])
app.do("paste", home + "/again.png")
check("still the same", digest(home + "/again.png") == digest(home + "/pasted.png"))
app.do("copy", "something else")
wait_for("the end when it is not needed any more", lambda: app.process.poll() == 0)
app.close()

# settings are kept, and so is what a person wrote in there
conf = home + "/config/plainview.conf"
with open(conf, "w") as f:
    f.write("# mine\n[plainview]\naccent=#ff0000\n")
app = drive.App(screen, f"{photos}/A.png", f"{photos}/b 10.png")
app.key("d")
app.key("b")
app.key("q", wait=.4)
with open(conf) as f:
    text = f.read()
check("settings", "# mine" in text and "accent=#ff0000" in text and "show_info=false" in text and
      "show_commands=false" in text, text)
app.close()
with open(conf, "w") as f:
    f.write("oops, not a setting\n[plainview]\naccent=#ff0000\n")
app = drive.App(screen, f"{photos}/A.png")
app.key("d")
with open(conf) as f:
    check("a file with a mistake is not overwritten", f.read().startswith("oops"))
app.close()

# a file that somebody else changed, and a folder we may not write to
app = drive.App(screen, f"{photos}/b 10.png")
app.key("r")
png(f"{photos}/b 10.png", 30, 30, lambda x, y: (1, 2, 3))
changed = digest(f"{photos}/b 10.png")
app.key("c", wait=.5)
app.key("Return")
app.key("r", wait=.8)
check("not replaced", digest(f"{photos}/b 10.png") == changed and "changed by another" in app.stderr(),
      app.stderr())
app.close()
if os.getuid():
    os.chmod(photos, 0o500)
    app = drive.App(screen, f"{photos}/A.png")
    app.key("r")
    app.key("s", drive.CTRL)
    wait_for("a copy in the home folder", lambda: os.path.exists(home + "/A-edited.png"))
    app.close()
    os.chmod(photos, 0o700)

screen.close()
print(f"window: {checks} checks passed")
