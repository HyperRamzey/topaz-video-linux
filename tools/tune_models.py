#!/usr/bin/env python3
"""Apply per-model TensorRT tuning profiles to Topaz Video.

Topaz keeps one JSON manifest per model in
    <prefix>/drive_c/ProgramData/Topaz Labs LLC/Topaz Video/models/<model>.json
The manifest selects which backends are offered and which tile ("block") sizes
the tiler may use. This tool rewrites the handful of fields that matter,
keeps a vendor snapshot (<model>.json.vendor) the first time it touches a
model, and can restore it.

Profiles live in configs/profiles/<name>.json:

    {
      "name": "4k",
      "description": "human readable purpose",
      "models": {
        "nyx-3": {
          "capabilities": [705, 806, 809, 1200],
          "scales": {"1": {"blocks": [672, 576]}},
          "baseQueueSize": 12,
          "blockOverlap": 48,
          "parallel": 0
        }
      }
    }

Every key is optional except "scales"; only the keys present are written, so a
profile is a declarative patch, not a whole-file replacement.

Usage:
    tools/tune_models.py --list
    tools/tune_models.py --status
    tools/tune_models.py --profile 4k
    tools/tune_models.py --profile 1080p --dry-run
    tools/tune_models.py --restore                 # every *.json.vendor
    tools/tune_models.py --restore nyx-3
    tools/tune_models.py --models-dir /path/to/models

Restart Topaz Video after changing a profile: manifests are read at startup.
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import sys
from pathlib import Path
from typing import NoReturn

REPO = Path(__file__).resolve().parent.parent
PROFILE_DIR = REPO / "configs" / "profiles"
DEFAULT_MODELS_DIR = Path(
    os.environ.get(
        "TOPAZ_MODELS_DIR",
        "/home/sanjxz/Faugus/default/drive_c/ProgramData/Topaz Labs LLC"
        "/Topaz Video/models",
    )
)
VENDOR_SUFFIX = ".json.vendor"


def die(msg: str) -> NoReturn:
    print(f"error: {msg}", file=sys.stderr)
    raise SystemExit(2)


def load_json(path: Path) -> dict | list:
    try:
        return json.loads(path.read_text())
    except FileNotFoundError:
        die(f"missing {path}")
    except json.JSONDecodeError as exc:
        die(f"{path} is not valid JSON: {exc}")


def vendor_path(manifest: Path) -> Path:
    return manifest.with_name(manifest.name + ".vendor")


def ensure_vendor(manifest: Path) -> None:
    """Snapshot the pristine manifest once.

    Installations that were tuned by hand may already carry a ``.orig`` copy
    taken before the first edit; prefer it over the current (possibly tuned)
    file so the backup really is vendor state.
    """
    backup = vendor_path(manifest)
    if backup.exists():
        return
    orig = manifest.with_name(manifest.name + ".orig")
    shutil.copy2(orig if orig.exists() else manifest, backup)


def apply_entry(manifest: Path, entry: dict, dry_run: bool) -> list[str]:
    doc = load_json(manifest)
    if not isinstance(doc, dict):
        return []  # table files (codecs, encoders) are not model manifests
    backends = doc.get("backends")
    if not isinstance(backends, dict) or "tensorrt" not in backends:
        return []
    trt = backends["tensorrt"]
    changes: list[str] = []

    def set_scalar(obj: dict, key: str, value, label: str) -> None:
        if obj.get(key) != value:
            obj[key] = value
            changes.append(label)

    if "capabilities" in entry:
        caps = entry["capabilities"]
        if not isinstance(caps, list) or not all(isinstance(c, int) for c in caps):
            die(f"{manifest.name}: capabilities must be a list of integers")
        set_scalar(trt, "capabilities", caps, "capabilities")
    if "parallel" in entry:
        set_scalar(trt, "parallel", int(entry["parallel"]), "parallel")
    if "baseQueueSize" in entry:
        set_scalar(doc, "baseQueueSize", int(entry["baseQueueSize"]), "baseQueueSize")
    if "blockOverlap" in entry:
        set_scalar(doc, "blockOverlap", int(entry["blockOverlap"]), "blockOverlap")

    scales = entry.get("scales") or {}
    if not isinstance(scales, dict):
        die(f"{manifest.name}: scales must be an object keyed by scale")
    declared = trt.get("scales") or {}
    for scale, fields in scales.items():
        if scale not in declared:
            die(f"{manifest.name}: profile targets scale {scale!r}, "
                f"manifest has {sorted(declared)}")
        target = declared[scale]
        for key in ("blocks", "batchSize"):
            if key not in fields:
                continue
            value = fields[key]
            if key == "blocks":
                if not isinstance(value, list) or not value or len(value) % 2:
                    die(f"{manifest.name}: blocks must be a flat list of W,H pairs")
                if not all(isinstance(v, int) and v > 0 for v in value):
                    die(f"{manifest.name}: block sizes must be positive integers")
            set_scalar(target, key, value, f"{scale}.{key}")

    if changes and not dry_run:
        ensure_vendor(manifest)
        manifest.write_text(json.dumps(doc, indent=4) + "\n")
    return changes


def cmd_list() -> int:
    profiles = sorted(PROFILE_DIR.glob("*.json"))
    if not profiles:
        print(f"no profiles in {PROFILE_DIR}")
        return 1
    for path in profiles:
        doc = load_json(path)
        if not isinstance(doc, dict):
            die(f"{path} must be a JSON object")
        print(f"{path.stem:<12} {doc.get('description', '')}")
        for model, entry in (doc.get("models") or {}).items():
            bits = []
            if "capabilities" in entry:
                bits.append(f"caps={entry['capabilities']}")
            for scale, fields in (entry.get("scales") or {}).items():
                if "blocks" in fields:
                    bits.append(f"scale{scale}.blocks={fields['blocks']}")
            print(f"    {model:<8} {'  '.join(bits)}")
    return 0


def cmd_status(models_dir: Path) -> int:
    manifests = sorted(models_dir.glob("*.json"))
    if not manifests:
        die(f"no manifests under {models_dir}")
    print(f"{'model':<10} {'caps':<26} {'scale blocks':<44} queue overlap")
    for path in manifests:
        doc = load_json(path)
        if not isinstance(doc, dict):
            continue
        backends = doc.get("backends")
        trt = backends.get("tensorrt") if isinstance(backends, dict) else None
        if not trt:
            continue
        blocks = " ".join(
            f"{s}:{fields.get('blocks')}" for s, fields in (trt.get("scales") or {}).items()
        )
        print(
            f"{path.stem:<10} {str(trt.get('capabilities')):<26} {blocks:<44} "
            f"{doc.get('baseQueueSize', '-')!s:<6} {doc.get('blockOverlap', '-')}"
        )
    return 0


def cmd_apply(name: str, models_dir: Path, dry_run: bool) -> int:
    path = PROFILE_DIR / f"{name}.json"
    if not path.exists():
        die(f"no such profile: {path}")
    doc = load_json(path)
    if not isinstance(doc, dict):
        die(f"{path} must be a JSON object")
    models = doc.get("models") or {}
    if not models:
        die(f"{path} has no models")
    print(f"profile {name}: {doc.get('description', '')}")
    missing = 0
    for model, entry in models.items():
        manifest = models_dir / f"{model}.json"
        if not manifest.exists():
            print(f"  {model:<8} skipped (not installed)")
            missing += 1
            continue
        changes = apply_entry(manifest, entry, dry_run)
        state = ", ".join(changes) if changes else "already matches"
        print(f"  {model:<8} {state}")
    if dry_run:
        print("dry run: nothing written")
    else:
        print("restart Topaz Video for the new manifests to take effect")
    return 0 if missing < len(models) else 1


def cmd_restore(models_dir: Path, names: list[str]) -> int:
    backups = (
        [models_dir / f"{n}{VENDOR_SUFFIX}" for n in names]
        if names
        else sorted(models_dir.glob(f"*{VENDOR_SUFFIX}"))
    )
    if not backups:
        die("no vendor backups found")
    for backup in backups:
        if not backup.exists():
            print(f"  {backup.name}: missing", file=sys.stderr)
            continue
        target = backup.with_name(backup.name[: -len(VENDOR_SUFFIX)])
        shutil.copy2(backup, target)
        print(f"  restored {target.name}")
    print("restart Topaz Video for the restored manifests to take effect")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=(__doc__ or "").splitlines()[0])
    parser.add_argument("--models-dir", type=Path, default=DEFAULT_MODELS_DIR)
    parser.add_argument("--list", action="store_true", help="show profiles")
    parser.add_argument("--status", action="store_true", help="show current manifest values")
    parser.add_argument("--profile", metavar="NAME", help="apply a profile")
    parser.add_argument("--restore", nargs="*", metavar="MODEL", help="restore vendor manifests")
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args(argv)

    models_dir: Path = args.models_dir
    if not models_dir.is_dir():
        die(f"models directory not found: {models_dir}")

    if args.list:
        return cmd_list()
    if args.status:
        return cmd_status(models_dir)
    if args.profile:
        return cmd_apply(args.profile, models_dir, args.dry_run)
    if args.restore is not None:
        return cmd_restore(models_dir, args.restore)
    parser.print_help()
    return 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
