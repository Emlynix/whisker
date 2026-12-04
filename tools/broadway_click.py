"""Left clicks into the app's window on a GTK Broadway display, as the
browser would send them; standard library only.

    python3 tools/broadway_click.py <display number> <x,y> [<x,y> ...]

Points are in the window's own pixels. Waits until the first top-level
surface appears, then clicks each point 600 ms apart. Broadway accepts
input only over its websocket, so this script speaks it: a handshake on
/socket, then masked binary frames of big-endian 32-bit words.

    browser -> broadwayd:  op, serial, time, args...  (input)
    broadwayd -> browser:  op, serial (LE), args...   ('s' = new surface)
"""
import base64
import os
import socket
import struct
import sys
import threading
import time

# Broadway listens on 8080 + the display number.
HTTP_BASE = 8080
OP_NEW_SURFACE = ord("s")
# Bytes before the arguments of an output op: op char, u32 serial.
OUT_HEADER = 5
EV_MOVE, EV_PRESS, EV_RELEASE = ord("m"), ord("b"), ord("B")
BUTTON_PRIMARY = 1
BUTTON1_MASK = 1 << 8
WS_BINARY = 0x82
WS_MASKED = 0x80
CLICK_GAP_S = 0.6
WAIT_S = 5.0


class Link:
    def __init__(self, display):
        self.sock = socket.create_connection(("127.0.0.1", HTTP_BASE + display))
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall((f"GET /socket HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\n"
                           f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n"
                           f"Sec-WebSocket-Protocol: broadway\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        head = b""
        while b"\r\n\r\n" not in head:
            head += self.sock.recv(1)
        # Surfaces as broadwayd announces them: id -> (x, y, w, h).
        self.surfaces = {}
        threading.Thread(target=self.drain, daemon=True).start()

    def recv_exact(self, n):
        buf = b""
        while len(buf) < n:
            part = self.sock.recv(n - len(buf))
            if not part:
                raise EOFError
            buf += part
        return buf

    def drain(self):
        """Reads every output frame (broadwayd blocks on a full socket)."""
        try:
            while True:
                b0, b1 = self.recv_exact(2)
                n = b1 & 0x7F
                if n == 126:
                    n = struct.unpack(">H", self.recv_exact(2))[0]
                elif n == 127:
                    n = struct.unpack(">Q", self.recv_exact(8))[0]
                data = self.recv_exact(n)
                if b0 & 0x0F == 2 and data and data[0] == OP_NEW_SURFACE:
                    sid, x, y, w, h = struct.unpack("<5H", data[OUT_HEADER:OUT_HEADER + 10])
                    self.surfaces[sid] = (x, y, w, h)
        except (EOFError, OSError):
            pass

    def send(self, words):
        body = b"".join(struct.pack(">i", v) for v in words)
        mask = os.urandom(4)
        masked = bytes(c ^ mask[i % 4] for i, c in enumerate(body))
        self.sock.sendall(bytes((WS_BINARY, WS_MASKED | len(body))) + mask + masked)

    def pointer(self, op, sid, at, x, y, state, extra=()):
        # serial 0 = "the last one"; time 0 = "the last seen".
        self.send([op, 0, 0, sid, sid, at[0] + x, at[1] + y, x, y, state, *extra])


def main():
    display = int(sys.argv[1].lstrip(":"))
    points = [tuple(int(v) for v in p.split(",")) for p in sys.argv[2:]]
    link = Link(display)
    deadline = time.time() + WAIT_S
    while not link.surfaces and time.time() < deadline:
        time.sleep(0.05)
    if not link.surfaces:
        sys.exit("no surface")
    # The main window: the largest surface.
    sid, (sx, sy, _, _) = max(link.surfaces.items(), key=lambda s: s[1][2] * s[1][3])
    for x, y in points:
        link.pointer(EV_MOVE, sid, (sx, sy), x, y, 0)
        link.pointer(EV_PRESS, sid, (sx, sy), x, y, 0, (BUTTON_PRIMARY,))
        link.pointer(EV_RELEASE, sid, (sx, sy), x, y, BUTTON1_MASK, (BUTTON_PRIMARY,))
        time.sleep(CLICK_GAP_S)


if __name__ == "__main__":
    main()
