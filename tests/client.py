# SPDX-License-Identifier: GPL-3.0-or-later
"""Talks to plainview-codec the way the window does (see src/proto.h)."""
import mmap
import os
import socket
import struct
import subprocess

REPLY = struct.Struct("=4I2d3Ii Q200s")
ASK = struct.Struct("=4I3d")
PIXELS, FILE, FAILED = 1, 2, 3
WHOLE, OPAQUE, ANIMATED, VECTOR, MORE, DAMAGED, OTHER = 1, 2, 4, 8, 16, 32, 64
CODEC = os.environ.get("CODEC", os.path.join(os.path.dirname(__file__), "../build/plainview-codec"))


class Reply:
    def __init__(self, data, fd):
        (self.version, self.kind, self.flags, self.reason, self.width, self.height, self.w, self.h,
         self.stride, self.delay, self.size, text) = REPLY.unpack(data)
        self.text = text.split(b"\0")[0].decode()
        self.data = b""
        if fd is not None:
            if self.size:
                with mmap.mmap(fd, self.size, prot=mmap.PROT_READ) as m:
                    self.data = m[:]
            os.close(fd)

    def pixel(self, x, y):
        """a, r, g, b with alpha multiplied in"""
        v = struct.unpack_from("=I", self.data, y * self.stride + 4 * x)[0]
        return v >> 24, v >> 16 & 255, v >> 8 & 255, v & 255


class Codec:
    def __init__(self, path, *args, env=None):
        self.sock, other = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.sock.settimeout(60)
        # the codec wants the image as 0 and the socket as 3
        wrap = 'exec "$0" "$@" 3<&"$SOCK"'
        with open(path, "rb") as f:
            self.process = subprocess.Popen(
                ["bash", "-c", wrap, CODEC, *map(str, args)], stdin=f, pass_fds=[other.fileno()],
                env={**(env or os.environ), "SOCK": str(other.fileno())})
        other.close()

    def reply(self):
        data, fds, _, _ = socket.recv_fds(self.sock, REPLY.size, 1)
        if len(data) != REPLY.size:
            return None  # it died
        return Reply(data, fds[0] if fds else None)

    def ask(self, kind, w=0, h=0, scale=0, x=0, y=0):
        self.sock.send(ASK.pack(kind, w, h, 0, scale, x, y))

    def close(self):
        self.sock.close()
        return self.process.wait(20)


def ext(path):
    return path.rpartition(".")[2].lower()


def view(path, w=0, h=0, magick=False):
    c = Codec(path, "view", ext(path), w, h, *["magick"] * magick)
    r = c.reply()
    c.close()
    return r


def save(path, kind, x=0, y=0, w=0, h=0, mirror=0, quarter=0, magick=False):
    c = Codec(path, "save", ext(path), kind, x, y, w, h, mirror, quarter, *["magick"] * magick)
    r = c.reply()
    c.close()
    return r
