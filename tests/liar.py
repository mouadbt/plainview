#!/usr/bin/python3 -I
# SPDX-License-Identifier: GPL-3.0-or-later
"""Takes the place of plainview-codec: one that a bad image has taken over (see window.py)."""
import fcntl
import os
import socket
import struct
import sys
import time

REPLY = struct.Struct("=4I2d3Ii Q200s")
PIXELS, FILE, FAILED = 1, 2, 3
window = socket.socket(fileno=3)
lie = os.environ["LIE"]


def send(kind, fd=None, flags=3, side=100, size=40000, text=b""):
    data = REPLY.pack(1, kind, flags, 2, side, side, side, side, side * 4, 100, size, text)
    socket.send_fds(window, [data], [] if fd is None else [fd])


def memory(sealed=True):
    fd = os.memfd_create("x", os.MFD_ALLOW_SEALING)
    os.write(fd, b"\x40\x80\xc0\xff" * 10000)
    if sealed:
        fcntl.fcntl(fd, fcntl.F_ADD_SEALS, 15)
    return fd


if sys.argv[1] == "save" and lie == "take memory away":
    fd = memory(False)
    send(FILE, fd)
    while True:
        os.ftruncate(fd, 0)
        os.ftruncate(fd, 40000)
elif sys.argv[1] == "save" and lie == "never answer":
    time.sleep(100)
elif lie == "a file as memory":
    send(PIXELS, 0)
elif lie == "wrong size":
    send(PIXELS, memory(), side=20000, size=1 << 40)
elif lie == "too many answers":
    fd = memory()
    while True:
        send(PIXELS, fd, flags=7)
elif lie == "talk to the terminal":
    send(FAILED, text=b"\x1b]0;a new title\x07\xc2\x9b31m\xff")
elif lie == "files without a message":
    socket.send_fds(window, [b""], [0, 0, 0])
else:
    send(PIXELS, memory())
time.sleep(5)
