#!/usr/bin/env python3
"""Patch the shipped QML so the main window is visible from creation.

Why this is needed
------------------
`TMainApp.qml` (compiled into `Topaz Video.exe` as a Qt resource) declares

    ApplicationWindow {
        id: mainApp
        visible: false
        ...
        Component.onCompleted: {
            ...
            mainSettings.restoreWindow();
            // mainApp.visible = true;          <-- commented out in the shipped build
            if (constants.app.isMac && ...) mainApp.showFullScreen();
            else mainApp.visibility = mainSettings.appWindowVisibility;
        }

so the only thing that shows the window is that `visibility` assignment (and on
macOS the explicit `showFullScreen()`). Under wine no window becomes visible
even with `appWindowVisibility` set to Windowed, Maximized or FullScreen, so the
window is forced visible at construction instead: `visible: false` becomes
`visible: true` (padded to the same byte length, so the resource size does not
change).

How it patches
--------------
The QML lives in zlib streams inside the image, each preceded by two big-endian
u32 fields (compressed length + 4, inflated length). This walks the image for
zlib streams that inflate to text containing `id: mainApp` - there are two
copies, `qrc:/TMainApp.qml` and the `mainapp/` module copy, and both are patched
- rewrites that text, recompresses it and writes it back **in place**, only when
the new stream fits in the space the old one occupied (leftover bytes are zero
filled; inflate ignores them after the stream ends). Every following resource
keeps its offset, which is what makes an in-place patch safe.

The recompressed stream is a few bytes larger than the original on its own, so
the vendor's dead comment line - the very line that would have shown the window
- is blanked to the same byte length to recover the budget.

Nothing copyrighted lives in this repository: only this patch program runs
against the binary the operator already installed.

Usage:
  qml-force-visible.py "/path/to/Topaz Video.exe" [--revert]
"""
from __future__ import annotations

import argparse
import re
import shutil
import struct
import sys
import zlib
from pathlib import Path

ZLIB_HEADERS = re.compile(b"\x78[\x01\x5e\x9c\xda]")
MARKER = b"id: mainApp"
# Anchored on the main window itself: the file contains several other
# "visible: false" declarations (dialogs), and patching those would be wrong.
NEEDLE = b"id: mainApp\r\n    visible: false"
REPLACEMENT = b"id: mainApp\r\n    visible: true "  # identical byte count
DEAD_COMMENT = b"        // mainApp.visible = true;"

# QWindowKit (windowAgent) re-parents the window into its own frameless host.
# Under wine the Qt window is then never mapped, so with --no-windowagent the
# calls are reduced to no-ops of identical byte length (valid JS: "void 0;").
WINDOWAGENT_CALLS = (
    b"windowAgent.setup(mainApp);",
    b"titleBarWin.register();",
)


def inflate_at(blob: bytes, offset: int) -> tuple[bytes, int] | None:
    """Inflate the zlib stream at `offset`; return (data, bytes_consumed)."""
    try:
        engine = zlib.decompressobj()
        out = engine.decompress(blob[offset:])
    except zlib.error:
        return None
    if not out:
        return None
    return out, len(blob) - offset - len(engine.unused_data)


def find_main_qmls(blob: bytes) -> list[tuple[int, bytes, int]]:
    """Every stream holding the main window QML: (offset, text, compressed_len)."""
    found: list[tuple[int, bytes, int]] = []
    position = 0
    while True:
        match = ZLIB_HEADERS.search(blob, position)
        if not match:
            return found
        offset = match.start()
        result = inflate_at(blob, offset)
        if result and MARKER in result[0]:
            found.append((offset, result[0], result[1]))
            position = offset + max(result[1], 2)
        else:
            position = offset + 2


def smallest_stream(data: bytes) -> bytes:
    """Best zlib encoding of `data` over levels, strategies and memLevels.

    The in-place patch has a fixed byte budget: default settings overshoot by
    four bytes on this payload, while level 8 with memLevel 8 fits.
    """
    best: bytes | None = None
    for level in (9, 8, 7, 6):
        for strategy in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_FILTERED, zlib.Z_RLE):
            for mem_level in (9, 8):
                engine = zlib.compressobj(level, zlib.DEFLATED, 15, mem_level, strategy)
                candidate = engine.compress(data) + engine.flush()
                if best is None or len(candidate) < len(best):
                    best = candidate
    assert best is not None
    return best


def patch_stream(data: bytearray, offset: int, text: bytes, compressed_len: int,
                 no_windowagent: bool = False) -> bool:
    """Patch one stream in place. Returns True when it was modified."""
    header = struct.unpack_from(">II", data, offset - 8)
    delta = header[0] - compressed_len
    print(f"  stream {offset:#x}: header={header} compressed={compressed_len} "
          f"inflated={len(text)} delta={delta}")

    if delta not in (0, 4) or header[1] != len(text):
        print("    header does not describe this stream; skipping", file=sys.stderr)
        return False

    patched = text.replace(NEEDLE, REPLACEMENT, 1)
    if no_windowagent:
        for call in WINDOWAGENT_CALLS:
            if call in patched:
                patched = patched.replace(call, b"void 0;" + b" " * (len(call) - 7), 1)
    if DEAD_COMMENT in patched:
        patched = patched.replace(DEAD_COMMENT, b" " * len(DEAD_COMMENT), 1)
    if len(patched) != len(text):
        print("    replacement changed the length; skipping", file=sys.stderr)
        return False

    stream = smallest_stream(patched)
    if len(stream) > compressed_len:
        print(f"    needs {len(stream)} bytes, {compressed_len} available; skipping",
              file=sys.stderr)
        return False

    data[offset:offset + compressed_len] = stream + b"\x00" * (compressed_len - len(stream))
    struct.pack_into(">I", data, offset - 8, len(stream) + delta)
    print(f"    patched: 'visible: false' -> 'visible: true' "
          f"({len(stream)}/{compressed_len} bytes)")
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--revert", action="store_true", help="restore the backup")
    parser.add_argument("--no-windowagent", action="store_true",
                        help="also neutralise QWindowKit's frameless-window calls")
    args = parser.parse_args()

    binary: Path = args.binary
    if not binary.is_file():
        print(f"not a file: {binary}", file=sys.stderr)
        return 1
    backup = binary.with_suffix(binary.suffix + ".topazorig")

    if args.revert:
        if not backup.exists():
            print(f"no backup at {backup}", file=sys.stderr)
            return 1
        shutil.copy2(backup, binary)
        print(f"restored {binary} from {backup}")
        return 0

    if not backup.exists():
        shutil.copy2(binary, backup)
        print(f"backup -> {backup}")

    data = bytearray(backup.read_bytes())
    streams = find_main_qmls(bytes(data))
    if not streams:
        print("could not find the main QML stream", file=sys.stderr)
        return 1
    print(f"found {len(streams)} main-window streams")

    changed = 0
    for offset, text, compressed_len in streams:
        if NEEDLE not in text:
            print(f"  stream {offset:#x}: " +
                  ("already patched" if REPLACEMENT in text else "no 'visible: false'"))
            continue
        if patch_stream(data, offset, text, compressed_len, args.no_windowagent):
            changed += 1

    if not changed:
        print("nothing to patch")
        return 0

    binary.write_bytes(bytes(data))

    # verify by re-reading what is now on disk
    verify = find_main_qmls(binary.read_bytes())
    patched = sum(1 for _o, t, _c in verify if REPLACEMENT in t and NEEDLE not in t)
    print(f"verified: {patched} stream(s) on disk contain 'visible: true' and none keep "
          f"'visible: false'")
    if patched < changed:
        print("verification failed; restoring backup", file=sys.stderr)
        shutil.copy2(backup, binary)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
