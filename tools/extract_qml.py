#!/usr/bin/env python3
"""Extract the QML sources compiled into a Qt binary.

Topaz Video links its QML as Qt resources (zlib streams inside the image), which
is the only place the window logic can be read - the shipped build hides the main
window in QML, not in C++.

The resource container header is not where the documented RCC layout puts it
(the name section begins at a valid entry but no candidate header satisfies both
the name and tree offsets), so this does not parse the container. It inflates
every zlib stream in the image and keeps the payloads that are QML, which is
enough to read the sources and is what produced the finding that
`TMainApp.qml` declares `visible: false` and comments out `mainApp.visible = true`.

The exact section bases can also be recovered from the binary's own startup code:
`qRegisterResourceData(version, tree, names, data)` is called once per blob with
those addresses as arguments (`rdx`, `r8`, `r9`), which is how the two
`TMainApp.qml` copies were located.

Usage:
  extract_qml.py "/path/to/Topaz Video.exe" /tmp/qml-out
"""
from __future__ import annotations

import argparse
import re
import sys
import zlib
from pathlib import Path

ZLIB_HEADERS = re.compile(b"\x78[\x01\x5e\x9c\xda]")
QML_MARKERS = (b"import QtQuick", b"import QtQml")


def looks_like_qml(data: bytes) -> bool:
    head = data[:4096]
    return any(marker in head for marker in QML_MARKERS)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("outdir", type=Path)
    parser.add_argument("--min-size", type=int, default=256)
    args = parser.parse_args()

    if not args.binary.is_file():
        print(f"not a file: {args.binary}", file=sys.stderr)
        return 1
    blob = args.binary.read_bytes()
    args.outdir.mkdir(parents=True, exist_ok=True)

    written = skipped = 0
    position = 0
    while True:
        match = ZLIB_HEADERS.search(blob, position)
        if not match:
            break
        offset = match.start()
        try:
            engine = zlib.decompressobj()
            payload = engine.decompress(blob[offset:])
        except zlib.error:
            position = offset + 2
            skipped += 1
            continue
        consumed = len(blob) - offset - len(engine.unused_data)
        position = offset + max(consumed, 2)

        if len(payload) < args.min_size or not looks_like_qml(payload):
            continue
        target = args.outdir / f"{offset:08x}.qml"
        target.write_bytes(payload)
        written += 1
        # the first Component/Window declaration usually names the file
        hint = re.search(rb"^\s*(ApplicationWindow|Window|Item|Rectangle)\b", payload, re.M)
        print(f"{offset:#010x} {len(payload):7d} bytes  "
              f"{hint.group(1).decode() if hint else '?'}  -> {target}")

    print(f"\n{written} QML payloads written, {skipped} non-zlib candidates skipped")
    return 0 if written else 1


if __name__ == "__main__":
    sys.exit(main())
