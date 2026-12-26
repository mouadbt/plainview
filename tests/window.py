#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The whole program, with real mouse and key events, on a screen nobody sees."""
import hashlib
import os
import random
import shutil
import signal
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
check("without another word", all(line.startswith("plainview: can't open c.gif: ") for line in app.stderr().splitlines()),
      app.stderr())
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

# --- when things go wrong in the middle of it ---
bad_disk = lambda **how: {"LD_PRELOAD": drive.BUILD + "/slow.so", **{k: str(v) for k, v in how.items()}}
odd = photos + "/odd"
os.makedirs(odd)
noise = random.Random(1)
png(f"{odd}/one.png", 100, 100, lambda x, y: noise.randbytes(3))     # 30 KB, whatever packs it
one = digest(f"{odd}/one.png")
there = lambda: sorted(os.listdir(odd))

app = drive.App(screen, f"{odd}/one.png", env=bad_disk(SLOW_WRITE=60))
app.key("r")
app.key("s", drive.CTRL, wait=.5)
check("still writing, and nobody sees half a file", "one-edited.png" not in there() and len(there()) == 2, there())
app.process.send_signal(signal.SIGHUP)
wait_for("the end", lambda: app.process.poll() == 0)
check("a signal waits for the file", there() == ["one-edited.png", "one.png"], there())
check("and all of it is there", client.view(f"{odd}/one-edited.png").flags == client.WHOLE | client.OPAQUE)
app.close()

app = drive.App(screen, f"{odd}/one.png", env=bad_disk(SLOW_WRITE=500, DISK_FULL=1))
app.key("r")
app.key("s", drive.CTRL, wait=.2)
app.key("q", wait=.1)
check("the window waits for the file", app.state()[1])
wait_for("a message", lambda: "not saved" in app.stderr())
check("and stays if it fails", app.process.poll() is None and app.state()[1] and app.title() == "one.png *")
check("nothing is left of it", there() == ["one-edited.png", "one.png"], there())
app.key("z", drive.CTRL)
app.key("q")
wait_for("the end", lambda: app.process.poll() == 0)
app.close()

app = drive.App(screen, f"{odd}/one.png", env=bad_disk(OLD_DISK=1))
app.key("r")
app.key("s", drive.CTRL)
wait_for("a copy on an old disk", lambda: "one-edited-2.png" in there())
app.close()
check("complete, too", digest(f"{odd}/one-edited-2.png") == digest(f"{odd}/one-edited.png") and len(there()) == 3)



def replace(app, shape):
    app.key("c", wait=.5)
    app.key(shape, wait=.4)
    app.key("Return", wait=.3)
    app.key("r")


app = drive.App(screen, f"{odd}/one.png", env=bad_disk(SLOW_SYNC=1000))
replace(app, "4")
time.sleep(.5)
png(f"{odd}/one.png", 30, 30, lambda x, y: (1, 2, 3))
wait_for("a message", lambda: "changed by another" in app.stderr())
check("changed while we wrote: not replaced", client.view(f"{odd}/one.png").width == 30 and len(there()) == 3)
app.close()

png(f"{odd}/two.png", 100, 60, lambda x, y: (x, y, 0))
two = digest(f"{odd}/two.png")
app = drive.App(screen, f"{odd}/two.png", env=bad_disk(SLOW_NAME=1200))
replace(app, "3")
wait_for("the original in the trash", lambda: os.path.exists(home + "/data/Trash/files/two.png"))
app.process.send_signal(signal.SIGTERM)
wait_for("the end", lambda: app.process.poll() == 0)
check("the new one got its name", client.view(f"{odd}/two.png").width == 60 and
      digest(home + "/data/Trash/files/two.png") == two and len(there()) == 4, there())
app.close()

for name in "\u00e4" * 125 + ".png", "x" * 251 + ".png":
    shutil.copy(f"{odd}/two.png", f"{odd}/{name}")
    app = drive.App(screen, f"{odd}/{name}")
    app.key("r")
    app.key("s", drive.CTRL)
    wait_for("a copy of a very long name", lambda: any(n[:9] == name[:9] and "-edited" in n for n in there()))
    app.close()

shutil.copy(f"{odd}/two.png", f"{odd}/not a.jpg")
app = drive.App(screen, f"{odd}/not a.jpg")
replace(app, "4")
time.sleep(.5)
check("a PNG is not replaced by a JPEG", digest(f"{odd}/not a.jpg") == digest(f"{odd}/two.png"))
app.close()

# --- a reader that a bad image has taken over ---
os.makedirs(home + "/liar")
shutil.copy(drive.BUILD + "/plainview", home + "/liar")
shutil.copy(drive.HERE + "/liar.py", home + "/liar/plainview-codec")
os.chmod(home + "/liar/plainview-codec", 0o755)
for lie in ("a file as memory", "wrong size", "too many answers", "talk to the terminal",
            "files without a message", "take memory away", "never answer"):
    app = drive.App(screen, f"{odd}/two.png", env={"LIE": lie}, program=home + "/liar/plainview")
    if lie == "take memory away":
        for _ in range(3):
            app.key("c", drive.CTRL, wait=.3)
            app.do("paste", home + "/lie.png")
        app.key("r")
        app.key("s", drive.CTRL, wait=.3)
        check("no file from it", not os.path.exists(f"{odd}/two-edited.png"))
    elif lie == "a file as memory":
        os.truncate(f"{odd}/two.png", 0)
        app.shot(home + "/lie.png")
        shutil.copy(home + "/data/Trash/files/two.png", f"{odd}/two.png")
    elif lie == "never answer":
        app.key("r")
        app.key("s", drive.CTRL, wait=.2)
        app.process.send_signal(signal.SIGTERM)
        time.sleep(.2)
        check("it waits for the file", app.process.poll() is None)
        app.process.send_signal(signal.SIGTERM)
        wait_for("but not twice", lambda: app.process.poll() is not None)
        app.close()
        continue
    app.shot(home + "/lie.png")
    check("not impressed by: " + lie, app.process.poll() is None, app.stderr())
    check("no commands for the terminal", not any(c < " " and c != "\n" or "\x7f" <= c < "\xa0" for c in app.stderr()))
    handles = [os.readlink(f"/proc/{app.process.pid}/fd/{n}") for n in os.listdir(f"/proc/{app.process.pid}/fd")]
    check("no files left open", sum(h.endswith("two.png") for h in handles) <= 1, lie, handles)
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
