#!/usr/bin/env python3
"""Generate compile_commands.json for the project-dir copies of the bridge sources.

The bridge sources live twice: here (the hand-edited copy that is committed) and in
the wine tree, where they are actually built. clangd needs to see them with the
wine build flags, or every include in the project copy is unresolved and the editor
reports a wall of phantom errors.

Rather than duplicating the flag list by hand, this script copies the entries the
wine build already produced and only swaps the input file for the project copy.
When wine's flags change, re-run it; nothing here encodes a flag itself.
"""
import json
import os
import sys
from pathlib import Path

PROJECT = os.path.dirname(os.path.abspath(__file__))
WINE = os.path.expanduser("~/work/wine-build/wine-master")

# project module dir -> wine module dir
MODULES = {
    "cudart": "dlls/cudart64_12",
    "nvcuda": "dlls/nvcuda",
    "nvrtc": "dlls/nvrtc64_130_0",
}


def load_wine_db(db_path):
    """Read wine's compile_commands.json, reporting a readable error."""
    try:
        raw = Path(db_path).read_text(encoding="utf-8")
    except OSError as exc:
        sys.exit(f"cannot read {db_path}: {exc}")
    try:
        return json.loads(raw)
    except json.JSONDecodeError as exc:
        sys.exit(f"{db_path} is not valid JSON: {exc}")


def write_out(entries):
    out_path = os.path.join(PROJECT, "compile_commands.json")
    try:
        Path(out_path).write_text(json.dumps(entries, indent=1) + "\n", encoding="utf-8")
    except OSError as exc:
        sys.exit(f"cannot write {out_path}: {exc}")


def main():
    db_path = os.path.join(WINE, "compile_commands.json")
    if not os.path.exists(db_path):
        sys.exit(f"missing {db_path} - configure and build wine first")

    # match on the module prefix: the sources sit in <module>/pe and <module>/unix
    wine_entries = load_wine_db(db_path)

    out = []
    missing = []
    for mod, wine_dir in MODULES.items():
        for entry in wine_entries:
            if not entry["file"].startswith(wine_dir + "/"):
                continue
            rel = os.path.relpath(entry["file"], wine_dir)
            local = os.path.join(PROJECT, mod, rel)
            if not os.path.exists(local):
                missing.append(os.path.join(mod, rel))
                continue
            copy = dict(entry)
            copy["file"] = local
            # the captured command carries -I<module> relative to the wine tree, which
            # would resolve "cudart.h" to the wine copy; point it at the project copy
            # instead so an edit here is what the editor sees.
            module_abs = os.path.join(PROJECT, mod)
            extra = f" -I{module_abs} -I{os.path.join(module_abs, os.path.dirname(rel))}"
            command = copy.get("command")
            if command is not None:
                copy["command"] = command.replace(
                    f"-I{wine_dir}", f"-I{module_abs}", 1) + extra
            out.append(copy)

    write_out(out)

    print(f"entries: {len(out)}")
    for mod in sorted(MODULES):
        count = sum(1 for e in out if e["file"].startswith(os.path.join(PROJECT, mod)))
        print(f"  {mod:<8} {count}")
    if missing:
        print(f"no wine counterpart (skipped): {', '.join(missing)}")


if __name__ == "__main__":
    main()
