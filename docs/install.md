# install.sh — automated prefix install and QML repack

`install.sh` automates the manual sequence in [`docs/SETUP.md`](SETUP.md) sections 5 and 6:
prefix creation/update, `vcrun2022`, the MSI install, the QML repack with patches 0005 and
0006, and removal of the three stale `.qmlc` cache entries. It does not build Wine, extract
the vendor installer, fetch CUDA, set up proxies or launch the application.

```bash
./install.sh --help
./install.sh --dry-run                       # plan only; writes nothing
./install.sh                                 # default prefix and Wine tree
./install.sh --prefix ~/Games/topaz --wine /opt/wine-topaz
```

## Requirements

* An extracted installer payload containing `TopazVideo.msi` **and** `PFiles/`
  (SETUP section 2). `payload/` is the default location.
* A patched Wine 11.22 tree: either a build tree (`tools/wine/wine` or `./wine`, and
  `server/wineserver`) or an installed tree (`bin/wine`, `bin/wineserver`, e.g.
  `/opt/wine-topaz`).
* `python3`, `patch`, `7z` (used by `qrc_patch.py` for tighter compression), `winetricks`
  (unless `--skip-vcrun`), and `flock` from util-linux.
* Network access for the MSI's neuroserver download (about 3 GB, extracted to about 11 GB)
  and for winetricks' VC++ runtime. If egress needs the SOCKS proxy from SETUP 5.4, this
  script does not wrap commands in proxychains; run the phases manually from SETUP instead.
* The application must not be running in the target prefix. The script detects a running
  instance and stops; it never kills processes. Use
  `TOPAZ_PREFIX=<prefix> ./run-topaz.sh --stop` first.

## Options

| Option | Meaning |
|---|---|
| `--prefix DIR` | Wine prefix (default `$HOME/Faugus/default`). |
| `--wine DIR` | Wine build tree or installed tree (default `$HOME/work/wine-build/wine-master`). |
| `--payload DIR` | Extracted installer directory (default `REPO/payload`). |
| `--dry-run` | Print the canonical command sequence and each phase's decision; execute and write nothing. |
| `--skip-vcrun` | Skip `winetricks -q -f vcrun2022`. |
| `--skip-repack` | Skip the QML repack and the `.qmlc` cleanup. |
| `--force-repack` | Repack even when the exe already differs from `.topazorig`, or when the backup md5 is not the vendor md5. The backup is never overwritten. |
| `-h`, `--help` | Usage. |

Environment equivalents (flags win): `TOPAZ_PREFIX`, `TOPAZ_WINE` (or `WINE`), `TOPAZ_PAYLOAD`,
`TOPAZ_LOG_DIR`, `TOPAZ_REPACK_DIR`, `TOPAZ_INSTALL_TIMEOUT` (default 7200 s),
`TOPAZ_VCRUN_TIMEOUT` (default 1800 s), `WINETRICKS` (binary name or path).

## Phases and idempotency

| Phase | Runs when | Skips when |
|---|---|---|
| 1. `wineboot -u` | prefix uninitialized, a bridge DLL is missing from `system32`, or its size differs from the build tree | prefix initialized and the bridge DLLs match |
| 2. `vcrun2022` | `winetricks.log` lacks `vcrun2022`, or the runtime DLLs are absent | both runtime DLLs exist and `winetricks.log` records the verb |
| 3. MSI install | `Topaz Video.exe` is absent | the executable exists (re-running the MSI would overwrite a repacked exe) |
| 4. QML repack | exe md5 equals the `.topazorig` md5, or `--force-repack` | exe already differs from `.topazorig` |
| 5. `.qmlc` cleanup | after phase 4 patches, or when the exe is already patched | `--skip-repack`, or the exe is not repacked |

Phase 1 also creates the `Z:` drive mapping (`/`) if the prefix lacks it, because `msiexec`
receives the Windows form of the payload path (`Z:\...\TopazVideo.msi`). Paths with spaces are
passed as a single argument.

After phase 1 the script installs the `nvEncodeAPI64` and `nvcuvid` placeholders into
`system32` when `nvencodeapi64/out/x86_64-windows/nvencodeapi64.dll` and
`nvcuvid/out/x86_64-windows/nvcuvid.dll` exist (built with
`make -C nvencodeapi64 WINE=...` and `make -C nvcuvid WINE=...`), so the bundled ffmpeg can
use NVENC and NVDEC through the host GPU.

A re-run after a successful install is a no-op: all phases report `skipped`, and only the
three named cache entries are removed if they reappear.

## Repack safety

* `Topaz Video.exe.topazorig` is the pristine vendor executable. It is created once with
  `cp -p` and never overwritten.
* The expected vendor md5 for Topaz Video 1.7.2 is
  `f4e89d1e1bd537631e8cc3873b9a5aeb`. If `.topazorig` exists with any other md5, phase 4
  refuses unless `--force-repack` is given. If no backup exists and the installed exe does
  not match the vendor md5, it also refuses: reinstall the MSI to recover a pristine exe.
* The repack is written to `Topaz Video.exe.repack.tmp` in the install directory and then
  moved over the installed name, so the old image is replaced in one rename. The input is
  always `.topazorig`.
* After repacking, the script verifies that the exe differs from `.topazorig`, that its size
  is unchanged, that `qrc_extract.py` still parses it, and that the patched MainPage.qml is
  present in the resource section.
* Patch application uses `patch --batch --no-backup-if-mismatch`; a rejected hunk aborts the
  run instead of forcing the patch. The extracted tree is
  `REPO/work/qml-repack` by default (`TOPAZ_REPACK_DIR` overrides it) and is recreated on
  every repack.

## Logs and command bounds

Every external command is bounded by coreutils `timeout`. Phase logs are appended under
`REPO/work/install-logs` (`TOPAZ_LOG_DIR` overrides):

* `wineboot.log` — `wineboot -u`, the wineserver wait and the `Z:` mapping
* `vcrun.log` — winetricks output
* `msiexec.log` — the `msiexec` transcript plus its exit code; the MSI's own log is
  `PREFIX/drive_c/topaz-install.log`
* `repack.log` — extraction, patch, repack and verification output

A failed command prints its full argv and the log path, and `msiexec` failures also print the
last 20 lines of the MSI log. A lock file keyed by the prefix (`work/install-logs/.lock-*`)
rejects a second concurrent run against the same prefix. The lock does not touch the prefix.

## After installation

`install.sh` does not launch the app. Use the launcher with the paths the script reports:

```bash
TOPAZ_PREFIX=/path/to/prefix TOPAZ_WINE=/path/to/wine ./run-topaz.sh
```

With the default prefix and Wine paths, `./run-topaz.sh` alone is enough. Model weights are
downloaded by the application on first use (SETUP 5.5); the first launch also accepts the
usual renderer/scene-graph overrides described in SETUP section 7.

## AV1 preview playback

The preview player bundled by the installer has no software AV1 decoder, so AV1 sources show
a black viewport and one repeated frame across the scrub strip. `install.sh` does not rebuild
the player; [`tools/rebuild-preview-dlls.sh`](../tools/rebuild-preview-dlls.sh) builds the six
61-series FFmpeg DLLs with libdav1d and zlib and deploys them with vendor backups. Add `--hw`
to enable NVDEC/NVENC in the player DLLs (hardware decode via `av1-nvdec-copy`, with
libdav1d as the fallback on GPUs without AV1 decode); that also needs the `nvcuvid` and
`nvencodeapi64` modules built from this repository. Details and verification are in
[`preview-av1-decode.md`](preview-av1-decode.md).

## Verified behaviour

On the reference machine this script was run against a fresh prefix under `work/` with the
in-tree Wine 11.22 build and the repository payload (winetricks exercised separately):

* `wineboot -u` created the prefix and installed the three bridge DLLs.
* `winetricks -q -f vcrun2022` installed the runtime and recorded the verb.
* `msiexec` exited 0; `InstallFinalize`/`INSTALL. Return value 1`; no rollback markers; the
  app executable and the 11 GB `neuroserver/` tree were present.
* The repack produced an executable whose md5 differs from the vendor md5
  (`f4e89d1e...`), with the same file size, parsing as a 357-entry RCC and containing the
  0005/0006 markers. A forced repack was byte-identical to the first repack.
* A re-run skipped phases 1–4, deleted exactly the three seeded `.qmlc` entries, left an
  unrelated cache file alone, and did not modify the executable.
* A synthetic prefix with a corrupted `.topazorig` was refused with exit 1 before any write.

Not exercised here: the application launch, model download, benchmark and export. Those are
covered by the verification sections of SETUP.
