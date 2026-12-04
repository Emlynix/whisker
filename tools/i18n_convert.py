"""Converts the Rust translation tables (`src/i18n.rs`) to C++.

    python tools/i18n_convert.py ../whisker/src/i18n.rs
    python tools/i18n_convert.py --git ../whisker master

Writes `src/i18n_tables.inc` (one `constexpr std::array` per language)
and replaces the `enum class T` block in `src/i18n.hpp`. Keys, order and
every string stay byte for byte as in Rust; the script decodes its own
output again and stops if anything differs.
"""

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
INC = ROOT / "src" / "i18n_tables.inc"
HPP = ROOT / "src" / "i18n.hpp"

TABLES = ["EN", "SK", "CS", "PL", "DE", "FR", "ES", "PT", "IT", "JA", "KO", "ZH_HANS", "ZH_HANT"]

INC_HEAD = """// Translation tables, one per language, in `T` order. Generated from the
// Rust tables by tools/i18n_convert.py; do not edit. Included only by
// i18n.cpp.
"""

ENUM_START = "enum class T : size_t {"
ENUM_END = "};"


def read_source(argv):
    """The text of i18n.rs, from a file or from a git revision."""
    if len(argv) == 3 and argv[0] == "--git":
        out = subprocess.run(["git", "-C", argv[1], "show", f"{argv[2]}:src/i18n.rs"], capture_output=True, check=True)
        return out.stdout.decode("utf-8")
    if len(argv) == 1:
        return Path(argv[0]).read_text(encoding="utf-8")
    sys.exit(__doc__)


def rust_unescape(body):
    """The value of a Rust string literal's body (between the quotes)."""
    out = []
    i = 0
    simple = {"n": "\n", "t": "\t", "r": "\r", "0": "\0", "\\": "\\", '"': '"', "'": "'"}
    while i < len(body):
        c = body[i]
        if c != "\\":
            out.append(c)
            i += 1
            continue

        e = body[i + 1]
        if e in simple:
            out.append(simple[e])
            i += 2
        elif e == "u":
            end = body.index("}", i)
            out.append(chr(int(body[i + 3 : end], 16)))
            i = end + 1
        elif e == "x":
            out.append(chr(int(body[i + 2 : i + 4], 16)))
            i += 4
        elif e == "\n":
            # Line continuation: the newline and the next line's indent go.
            i += 2
            while i < len(body) and body[i] in " \t\n\r":
                i += 1
        else:
            sys.exit(f"unknown escape \\{e}")
    return "".join(out)


STRING = re.compile(r'"((?:[^"\\]|\\.|\\\n)*)"', re.S)


def parse_keys(src):
    """`T` variants with their doc comments, in order."""
    m = re.search(r"pub enum T \{\n(.*?)\n\}", src, re.S)
    if not m:
        sys.exit("no `pub enum T`")
    keys = []
    docs = []
    for line in m.group(1).split("\n"):
        s = line.strip()
        if not s:
            continue
        if s.startswith("///"):
            docs.append(s[3:].strip())
            continue
        if s.startswith("#[") or s.startswith("//"):
            continue
        name = s.rstrip(",")
        if not re.fullmatch(r"[A-Z][A-Za-z0-9]*", name):
            sys.exit(f"odd variant line: {line!r}")
        keys.append((name, docs))
        docs = []
    return keys


def parse_table(src, name):
    m = re.search(rf"\nconst {name}: Table = \[\n(.*?)\n\];", src, re.S)
    if not m:
        sys.exit(f"no table {name}")
    body = m.group(1)
    rest = STRING.sub("", body)
    if re.sub(r"[\s,]", "", rest):
        sys.exit(f"table {name}: text outside strings: {rest.strip()[:80]!r}")
    return [rust_unescape(s) for s in STRING.findall(body)]


BACKSLASH = chr(92)

# Invisible characters outside the ranges below.
HIDDEN = (0x00AD, 0x200B, 0x200C, 0x200D, 0x200E, 0x200F, 0x2028, 0x2029, 0x2060, 0xFEFF)

SHORT = {chr(10): BACKSLASH + "n", chr(9): BACKSLASH + "t"}


def cpp_literal(value):
    """A C++ narrow literal holding the UTF-8 bytes of `value`. Printable
    text stays as it is (the build uses /utf-8); newlines and tabs keep
    their Rust escapes; quotes, backslashes and everything else invisible
    become octal escapes, which never run on."""
    out = ['"']
    for ch in value:
        if ch in SHORT:
            out.append(SHORT[ch])
            continue
        cp = ord(ch)
        invisible = cp < 0x20 or cp == 0x7F or 0x80 <= cp < 0xA0 or cp in HIDDEN or 0x202A <= cp <= 0x202E or 0x2066 <= cp <= 0x2069
        if ch in '"\\' or invisible:
            out.extend(f"\\{b:03o}" for b in ch.encode("utf-8"))
        else:
            out.append(ch)
    out.append('"')
    return "".join(out)


def cpp_unescape(lit):
    """Bytes of a literal made by `cpp_literal` (the self-check)."""
    raw = lit[1:-1]
    out = bytearray()
    i = 0
    while i < len(raw):
        if raw[i] == "\\" and raw[i + 1] in "nt":
            out.extend(b"\n" if raw[i + 1] == "n" else b"\t")
            i += 2
        elif raw[i] == "\\":
            out.append(int(raw[i + 1 : i + 4], 8))
            i += 4
        else:
            out.extend(raw[i].encode("utf-8"))
            i += 1
    return bytes(out)


def main():
    src = read_source(sys.argv[1:])
    keys = parse_keys(src)
    tables = {name: parse_table(src, name) for name in TABLES}

    for name, rows in tables.items():
        if len(rows) != len(keys):
            sys.exit(f"table {name}: {len(rows)} strings for {len(keys)} keys")

    # Tables.
    parts = [INC_HEAD]
    for name in TABLES:
        parts.append(f"\nconstexpr std::array<std::string_view, COUNT> {name} = {{\n")
        for value in tables[name]:
            lit = cpp_literal(value)
            if cpp_unescape(lit) != value.encode("utf-8"):
                sys.exit(f"self-check failed in {name}: {value!r}")
            parts.append(f"    {lit},\n")
        parts.append("};\n")
    INC.write_text("".join(parts), encoding="utf-8", newline="\n")

    # Key enum in the header.
    lines = [ENUM_START]
    for name, docs in keys:
        lines.extend(f"    // {d}".rstrip() for d in docs)
        lines.append(f"    {name},")
    lines.append(ENUM_END)
    hpp = HPP.read_text(encoding="utf-8")
    start = hpp.index(ENUM_START)
    end = hpp.index(ENUM_END, start) + len(ENUM_END)
    HPP.write_text(hpp[:start] + "\n".join(lines) + hpp[end:], encoding="utf-8", newline="\n")

    print(f"{len(keys)} keys, {len(TABLES)} tables; last key {keys[-1][0]}")


if __name__ == "__main__":
    main()
