"""Pixel comparison of two PNG screenshot sets, standard library only.

    python3 tools/pngdiff.py <dir a> <dir b> [--diff <out dir>]

Per scene (file name in both dirs): differing pixels, max channel
difference and bounding box (x0,y0-x1,y1 inclusive). With --diff, every
differing scene also gets a PNG: equal pixels dimmed, differing ones red.
"""
import os
import struct
import sys
import zlib

PNG_SIG = b"\x89PNG\r\n\x1a\n"
# Colour type -> channels.
CHANNELS = {0: 1, 2: 3, 4: 2, 6: 4}


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def load(path):
    """Returns (width, height, rows of RGBA bytes)."""
    data = open(path, "rb").read()
    if data[:8] != PNG_SIG:
        raise ValueError(f"{path}: not a PNG")
    pos, idat = 8, b""
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break
    if depth != 8 or interlace or ctype not in CHANNELS:
        raise ValueError(f"{path}: unsupported PNG (depth {depth}, type {ctype})")
    ch = CHANNELS[ctype]
    raw = zlib.decompress(idat)
    stride = w * ch
    rows, prev, i = [], bytearray(stride), 0
    for _ in range(h):
        f = raw[i]
        line = bytearray(raw[i + 1:i + 1 + stride])
        i += 1 + stride
        for x in range(stride):
            a = line[x - ch] if x >= ch else 0
            b = prev[x]
            c = prev[x - ch] if x >= ch else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + b) & 255
            elif f == 3:
                line[x] = (line[x] + ((a + b) >> 1)) & 255
            elif f == 4:
                line[x] = (line[x] + paeth(a, b, c)) & 255
        prev = line
        rows.append(to_rgba(line, ch))
    return w, h, rows


def to_rgba(line, ch):
    if ch == 4:
        return bytes(line)
    out = bytearray()
    for x in range(0, len(line), ch):
        px = line[x:x + ch]
        if ch == 3:
            out += px + b"\xff"
        elif ch == 1:
            out += bytes((px[0], px[0], px[0], 255))
        else:
            out += bytes((px[0], px[0], px[0], px[1]))
    return bytes(out)


def save(path, w, h, rows):
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    raw = b"".join(b"\x00" + r for r in rows)
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    open(path, "wb").write(PNG_SIG + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def compare(a, b):
    """Returns (count, max diff, bbox, diff rows) or a size mismatch text."""
    wa, ha, ra = a
    wb, hb, rb = b
    if (wa, ha) != (wb, hb):
        return f"size {wa}x{ha} vs {wb}x{hb}"
    count, worst = 0, 0
    x0, y0, x1, y1 = wa, ha, -1, -1
    out = []
    for y in range(ha):
        la, lb = ra[y], rb[y]
        if la == lb:
            out.append(bytes(v // 3 if i % 4 != 3 else 255 for i, v in enumerate(la)))
            continue
        row = bytearray()
        for x in range(wa):
            pa, pb = la[4 * x:4 * x + 4], lb[4 * x:4 * x + 4]
            if pa == pb:
                row += bytes((pa[0] // 3, pa[1] // 3, pa[2] // 3, 255))
                continue
            count += 1
            worst = max(worst, max(abs(pa[i] - pb[i]) for i in range(4)))
            x0, y0, x1, y1 = min(x0, x), min(y0, y), max(x1, x), max(y1, y)
            row += b"\xff\x00\x00\xff"
        out.append(bytes(row))
    return count, worst, (x0, y0, x1, y1), out


def main():
    args = sys.argv[1:]
    diff_dir = None
    if "--diff" in args:
        k = args.index("--diff")
        diff_dir = args[k + 1]
        del args[k:k + 2]
        os.makedirs(diff_dir, exist_ok=True)
    da, db = args
    names = sorted(set(os.listdir(da)) | set(os.listdir(db)))
    for n in names:
        if not n.endswith(".png"):
            continue
        pa, pb = os.path.join(da, n), os.path.join(db, n)
        if not (os.path.exists(pa) and os.path.exists(pb)):
            print(f"{n[:-4]:28} missing in {'a' if not os.path.exists(pa) else 'b'}")
            continue
        try:
            r = compare(load(pa), load(pb))
        except (ValueError, zlib.error) as e:
            print(f"{n[:-4]:28} unreadable: {e}")
            continue
        if isinstance(r, str):
            print(f"{n[:-4]:28} {r}")
            continue
        count, worst, box, rows = r
        if count == 0:
            print(f"{n[:-4]:28} same")
            continue
        print(f"{n[:-4]:28} {count:7} px  max {worst:3}  box {box[0]},{box[1]}-{box[2]},{box[3]}")
        if diff_dir:
            w, h, _ = load(pa)
            save(os.path.join(diff_dir, n), w, h, rows)


if __name__ == "__main__":
    main()
