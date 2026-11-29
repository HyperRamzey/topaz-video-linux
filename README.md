# topaz-linux — Topaz Video 1.7.2 on Linux under Wine

Topaz Video 1.7.2 is a Windows-only CUDA/DirectML video enhancer. This repository is the
working tree that makes it install, launch, render exports and run its benchmark on
Arch/CachyOS under a locally built Wine 11.22, with NVIDIA GPU compute and a patched Qt Quick
UI.

It is not affiliated with Topaz Labs. No vendor binary, QML source, model weight or licence
material is redistributed here: `patches/` contains only the project's own changes, vendor
files are extracted locally from an installer you provide, and the large extracts are
gitignored.

Reference machine: CachyOS/Arch x86_64, NVIDIA RTX 5070 (`10de:2f04`), driver 620.73.04,
Wine 11.22 (commit `c9afae1`), prefix `~/Faugus/default`.

## Status

| Area | State |
|---|---|
| MSI install | Works. Wine patch 0001 fixes `MsiEnumProductsExW`, which the vendor's `CachePackage` custom action needs. |
| Launch and UI | Works. The OpenGL RHI repaints correctly; the Vulkan wined3d renderer reports the real GPU. |
| Export | Verified end-to-end through the app's UI: a 2 s FFV1 1920x1080 yuv444p12le export produced 48 frames and decoded cleanly; Starlight (`astra`, `slm-1`) exported H.264, HEVC and AV1 at 1920x1080 through `h264_nvenc`/`hevc_nvenc`/`av1_nvenc`, and all three files decode with exit 0. |
| Benchmark | The full model list runs (Process -> Benchmark, or Ctrl+B) and every row gets a result. Aion 16X Slowmo can report ERR after retries. |
| GPU identity | `NVIDIA GeForce RTX 5070` with the correct LUID/serial; the app's GPU line reports `computeLevel:1200`, `cudaId:0`. Inference selects TensorRT from the model manifest. |
| GPU inference | TensorRT fp16/fp32 through the `nvcuda` bridge for every model that ships a TRT net: `nxl-1`, `nyx-2`, `hyp-1`, `pnat-1`, and `nyx-3` once its manifest advertises sm_120 (`1200`). `aion-1` has no TRT net and runs on onnx16. Throughput in `docs/PERFORMANCE.md` §10. |
| CUDA driver bridge | 602 exports; device enumeration and a real kernel run (`RESULT: PASS`). `cuGetExportTable` mirrors up to 8 host tables with 128 PE thunks each, covering the CUDA 12 worker table and cuFFT's context/object-walk tables. |
| Torch / neuroserver | torch 2.7.0+cu128 sees the GPU through `nvcuda.dll`: `torch.randn(..., device="cuda")`, kernel launches and fp32 `torch.fft` plans work, and the bundled interpreter runs Starlight inference. |
| CUDA runtime bridge | 288 exports, generated against CUDA 12.8; `cudaRuntimeGetVersion -> 12080`, device name correct. |
| NVRTC bridge | 27 exports; compiles PTX under Wine. |

Model inference runs on TensorRT. The engine selects a TRT backend from each model manifest's
capability list, not from the D3D12/DirectML device list; `cuGetExportTable` forwarding in the
`nvcuda` bridge is what lets TensorRT deserialize engines and reach the GPU. The DirectML
figures in `docs/PERFORMANCE.md` §1-9 are the pre-bridge baseline that §10 supersedes.

## What the pieces do

| Path | Purpose |
|---|---|
| `patches/0001-msi-squash-product-code.patch` | Wine `msi`: squash the caller's product code before `MsiEnumProductsExW` enumeration. |
| `patches/0002-register-bridge-modules.patch` | Wine `configure.ac`: register the three bridge DLLs with the build. |
| `patches/0003-d3d11-null-output-resource-creation.patch` | Wine `d3d11`: return `S_FALSE` for NULL-output resource validation instead of faulting. |
| `patches/0004-winex11-visible-only-composite.patch` | Wine `winex11.drv`: never composite a hidden child window into its toplevel. |
| `patches/0005-qml-container-repaint.patch` | Vendor QML repack: repaint the main window when an embedded container hides; queue-index guards. |
| `patches/0006-qml-benchmark-instances.patch` | Vendor QML repack: force `instances=0` and retry crashed benchmark entries. |
| `nvcuda/` | `nvcuda.dll` bridge: driver API PE thunks over `__wine_unix_call` to host `libcuda.so.1`. |
| `cudart/` | `cudart64_12.dll` bridge: runtime API, generated from the pinned CUDA 12.8 headers. |
| `nvrtc/` | `nvrtc64_130_0.dll` bridge: JIT compiler forwarding to host `libnvrtc.so.13`. |
| `nvencodeapi64/` | Vendored SveSop `nvEncodeAPI64` winelib DLL (LGPL-2.1+): the NVENC API the bundled ffmpeg loads, built against the same Wine tree. |
| `nvcuvid/` | Vendored SveSop `nvcuvid` winelib DLL (LGPL-2.1+): the NVDEC/cuvid API behind `-hwaccel cuda` and the preview player's `av1_nvdec`. |
| `probe/` | Standalone PE and native probes used as evidence (GPU, CUDA, DXGI, D3D11, window/input). |
| `tools/qrc_extract.py`, `tools/qrc_patch.py` | List, extract and repack Qt resource entries inside the vendor executable. |
| `tools/win_*.c` | Window enumeration/redraw/show probes kept from the UI investigation. |
| `run-topaz.sh` | Launcher: prefix, Wine build, renderer, scene-graph backend, stop/cleanup. |
| `lint.sh` | Project gate: patch shape, whitespace, object build, clangd DB check. |
| `gen_compile_commands.py` | Copies Wine's compile flags onto the project copies for clangd. |
| `PATCHES.md` | Per-patch detail, verification history and corrections. |
| `NOTES.md` | Install/build journal: every trap hit and how it was resolved. |
| `RE-NOTES.md` | Reverse-engineering notes: addresses, call chains, dead ends. |
| `docs/SETUP.md` | Full reproducible setup guide. |
| `docs/wine-d3d11-null-output-crash.md` | Bugzilla-ready report and reproducer for patch 0003. |

`payload/`, `qml_all/`, `qml-dump/`, `work/`, `Binary/`, `Icon/`, `shots/`, logs and
`compile_commands.json` are local build/install artefacts and are gitignored on purpose.

## Prebuilt wine packages

Tagged releases ship the patched wine built by CI from the pinned commit `c9afae1`, with
patches 0001-0004 applied, the `nvcuda`, `nvrtc64_130_0` and `cudart64_12` bridges compiled in
as builtin modules, and the `nvencodeapi64` and `nvcuvid` winelib modules installed under
`/opt/wine-topaz/lib/wine` for NVENC and NVDEC. Using one replaces Quick start step 3.

| asset | contents |
|---|---|
| `wine-topaz_<ver>_amd64.deb` | Debian/Ubuntu package; installs under `/opt/wine-topaz` and adds `/usr/bin/wine-topaz`. |
| `wine-topaz-<ver>-x86_64.tar.zst` | the same `/opt/wine-topaz` tree, for any x86_64 distribution. |
| `PKGBUILD` | Arch package that installs that tarball (`makepkg -si`); the source URL and checksum are filled in. |
| `topaz-bridges-<tag>-wine-11.22-x86_64.tar.gz` | the five module pairs (`nvcuda`, `nvrtc64_130_0`, `cudart64_12`, `nvencodeapi64`, `nvcuvid`), for a wine source tree you built yourself. |

```bash
# Debian/Ubuntu
sudo apt install ./wine-topaz_*.deb
# Arch/CachyOS (download PKGBUILD and the tarball into one directory first)
makepkg -si
```

The installed wine lives at `/opt/wine-topaz`. Point `run-topaz.sh` at it, or launch directly:

```bash
TOPAZ_WINE=/opt/wine-topaz /path/to/topaz-linux/run-topaz.sh
# equivalent manual launch
WINEPREFIX=$HOME/Faugus/default WINE_D3D_CONFIG=renderer=vulkan QSG_RHI_BACKEND=opengl \
    /opt/wine-topaz/bin/wine 'C:\Program Files\Topaz Labs LLC\Topaz Video\Topaz Video.exe'
```

## Quick start

The full sequence, with explanations and failure handling, is in [`docs/SETUP.md`](docs/SETUP.md).
This is the condensed path.

```bash
export REPO=/mnt/aosp/Projects/topaz-linux
export WINE=$HOME/work/wine-build/wine-master
export WINEPREFIX=$HOME/Faugus/default

# 1. Arch packages (see SETUP section 1 for the notes on each group)
sudo pacman -S --needed base-devel ccache python clang lld mingw-w64 autoconf \
    msitools p7zip winetricks cuda
# Investigation-only, not needed to build or run: proxychains-ng tesseract
# tesseract-data-eng xorg-xwininfo xdotool imagemagick

# 2. Extract the installer you obtained into payload/ (see SETUP section 2)
mkdir -p "$REPO/payload"
7z x -o"$REPO/payload" ~/Downloads/Topaz.Video.v1.7.2/Topaz.Video.v1.7.2.exe

# 3. Build Wine 11.22 with patches 0001-0004 and the bridge modules
# Pinned revision: commit c9afae1 (the wine-11.22 tag has moved since; CI builds
# exactly this revision). See docs/SETUP.md section 3.1.
mkdir -p "$WINE"
git init "$WINE"
git -C "$WINE" remote add origin https://gitlab.winehq.org/wine/wine.git
git -C "$WINE" fetch --depth 1 origin c9afae1540f7a0a59600862bacc76e1825455391
git -C "$WINE" checkout -q FETCH_HEAD
cd "$WINE"
git apply "$REPO/patches/0001-msi-squash-product-code.patch"
git apply "$REPO/patches/0002-register-bridge-modules.patch"
git apply "$REPO/patches/0003-d3d11-null-output-resource-creation.patch"
git apply "$REPO/patches/0004-winex11-visible-only-composite.patch"
cp -r "$REPO/nvcuda" dlls/nvcuda
cp -r "$REPO/nvrtc"  dlls/nvrtc64_130_0
cp -r "$REPO/cudart" dlls/cudart64_12
rm -rf dlls/nvcuda/__pycache__ dlls/nvrtc64_130_0/__pycache__ dlls/cudart64_12/__pycache__
autoconf -f
# x86_64 only: the prefix is 64-bit and the bridge modules do not compile for i386.
CC="ccache gcc" CXX="ccache g++" ./configure --disable-tests \
    --host=x86_64-pc-linux-gnu --build=x86_64-pc-linux-gnu --enable-archs=x86_64
make -j"$(nproc)"

# Optional but recommended: NVENC/NVDEC for hardware encode and decode
# (in the prebuilt packages). run-topaz.sh adds the outputs to WINEDLLPATH.
make -C "$REPO/nvencodeapi64" WINE="$WINE"
make -C "$REPO/nvcuvid" WINE="$WINE"

# 4. Runtime dependency of the cudart bridge (CUDA 12.8, not the host 13.x)
"$REPO/cudart/fetch_sdk12.sh"

# 5. Prefix: install the builtin bridges, then the MSVC runtime the MSI actions need
cd "$WINE"
WINEPREFIX="$WINEPREFIX" ./wine wineboot -u
WINE="$WINE/wine" WINESERVER="$WINE/server/wineserver" \
    WINEPREFIX="$WINEPREFIX" WINEDEBUG=-all winetricks -q -f vcrun2022

# 6. Install from the extracted payload (the MSI needs PFiles/ beside it)
WINEPREFIX="$WINEPREFIX" ./wine msiexec /i \
    'Z:\mnt\aosp\Projects\topaz-linux\payload\TopazVideo.msi' \
    /qn /L*v 'C:\topaz-install.log'

# 7. Repack the vendor QML with 0005 + 0006 (see SETUP section 6)
TV="$WINEPREFIX/drive_c/Program Files/Topaz Labs LLC/Topaz Video"
[ -f "$TV/Topaz Video.exe.topazorig" ] || cp -p "$TV/Topaz Video.exe" "$TV/Topaz Video.exe.topazorig"
rm -rf "$REPO/work/qml-repack"
for d in startup videomanager workflows; do
    python3 -I "$REPO/tools/qrc_extract.py" "$TV/Topaz Video.exe.topazorig" \
        extract "/$d/" "$REPO/work/qml-repack"
done
( cd "$REPO/work/qml-repack" \
  && patch -p1 < "$REPO/patches/0005-qml-container-repaint.patch" \
  && patch -p1 < "$REPO/patches/0006-qml-benchmark-instances.patch" )
python3 -I "$REPO/tools/qrc_patch.py" "$TV/Topaz Video.exe.topazorig" \
    "$REPO/work/qml-repack" "$TV/Topaz Video.exe"
# prefix user is steamuser on the Faugus-created prefix; adjust if yours differs
C="$WINEPREFIX/drive_c/users/steamuser/AppData/Local/Topaz Labs LLC/Topaz Video/cache/qmlcache"
rm -f "$C/caff147790fb2e19a7d81b06c4c2b620f040e76d.qmlc" \
      "$C/8d4c6deb3f4dc60b19ef118262541c706e86a57f.qmlc" \
      "$C/64494d50044d532eab0e907d827f00874e9b78a1.qmlc"

# 8. Launch
"$REPO/run-topaz.sh"
```

`run-topaz.sh` defaults to the paths above; override them with
`TOPAZ_WINE=... TOPAZ_PREFIX=... ./run-topaz.sh` instead of editing the script. `TOPAZ_WINE`
accepts either a build tree or an installed tree such as `/opt/wine-topaz`.

Steps 5–7 are automated by [`install.sh`](install.sh): it creates or updates the prefix,
installs `vcrun2022`, runs the MSI, repacks the QML and clears the stale caches, skipping
every phase that is already done. It needs the `payload/` directory from step 2; run
`./install.sh --dry-run` first. Details in [`docs/install.md`](docs/install.md).

## Launch environment

`run-topaz.sh` sets the configuration that the app needs on a live KDE/XWayland session:

* `QSG_RHI_BACKEND=opengl` — the Qt Quick OpenGL RHI over Wine's WGL. The D3D11 RHI and the
  software backend paint the first frame and then go stale until the window is resized;
  software remains useful only for headless Xvfb captures.
* `WINE_D3D_CONFIG=renderer=vulkan` — Wine's GL backend guesses the card from the GL renderer
  string and has no Blackwell entry, so it reports a GTX 470; the Vulkan backend uses the real
  `VkPhysicalDeviceProperties.deviceID` (`10de:2f04`).
* `PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True` — inherited by the `neuroserver` child.
  On a 12 GB card whose desktop already holds a few GiB, PyTorch's default cache fragments and
  Starlight's VAE encoder OOMs in plan setup (a 450 MiB request with ~460 MiB "free" while
  4.3 GiB is allocated). With expandable segments, Starlight 2/HQ and Hyperion 2 complete at
  ~11.7 GB peak. Override or disable with
  `PYTORCH_CUDA_ALLOC_CONF=... ./run-topaz.sh` (an empty value disables it).
* `WINEDEBUG=-all` by default, still overridable with `WINEDEBUG=+loaddll ./run-topaz.sh`.
* `QT_QPA_PLATFORM` is unset: the KDE session exports a Linux Qt plugin list that a Windows Qt
  cannot use.

`./run-topaz.sh --stop` stops the app, `crashpad_handler` and the prefix's `wineserver`. Do not
wrap the app in `timeout`; killing the client leaves dead-client windows on screen.

Point the KDE menu entry at the same script so the icon launches the patched build rather than
wine's generated `.lnk` stub:

```ini
[Desktop Entry]
Type=Application
Name=Topaz Video
Exec=/path/to/topaz-linux/run-topaz.sh
Path=/path/to/topaz-linux
Icon=1EA2_mainapp.0
StartupWMClass=topaz video.exe
```

## Model tuning profiles

Tile size dominates TensorRT throughput, and the best tile depends on the output
resolution: a 1024x1088 tile wastes the least padding on a 1080p frame, but at 4K the
overlap waste flips the winner to 672x576 (about 30% faster for Nyx and Nyx High
Fidelity). The app reads one JSON manifest per model at startup, so tile candidates,
the TensorRT capability list and queue depth are all user-editable.
`tools/tune_models.py` applies those edits from profile files and snapshots the
original manifest.

Profiles live in `configs/profiles/<name>.json` and are declarative patches — only the
keys present are written:

```json
{
  "name": "4k",
  "description": "672x576 tiles for Nyx/Nyx HF; vendor lists elsewhere",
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
```

| key | target in the manifest | meaning |
|---|---|---|
| `capabilities` | `backends.tensorrt` | compute capabilities the TRT backend accepts; `1200` is Blackwell (sm_120). A model missing your GPU's entry silently falls back to the fp32 ONNX path — this is what kept Nyx High Fidelity at 2 fps. |
| `scales.<s>.blocks` | `backends.tensorrt.scales.<s>` | flat list of `W,H` tile candidates the tiler picks from (not one fixed tile). |
| `scales.<s>.batchSize` | same | frames batched per tile pass. |
| `baseQueueSize`, `blockOverlap` | top level | tile queue depth, and tile overlap in pixels. |
| `parallel` | `backends.tensorrt` | `>0` lets an `instances=N` flag spawn N+1 TRT instances; at 100% GPU utilization this measured slower. |

Commands (defaults to the Faugus prefix; override with `--models-dir` or
`TOPAZ_MODELS_DIR`):

```bash
tools/tune_models.py --list                  # profiles and their patches
tools/tune_models.py --status                # current manifest values
tools/tune_models.py --profile 4k --dry-run  # show what would change
tools/tune_models.py --profile 4k            # apply
tools/tune_models.py --restore nyx-3         # put the vendor manifest back
```

The first time a model is changed, the pristine manifest is saved as
`<model>.json.vendor` (an existing `.orig` snapshot is preferred over the current
file). **Restart Topaz Video after applying a profile** — manifests are read once at
startup.

Shipped profiles:

* `1080p` — vendor tile lists (measured optimal at 1920x1080) plus the Nyx High
  Fidelity capability fix. Apply this before running the in-app benchmark so the
  numbers stay comparable with other cards.
* `4k` — `672x576` tiles for Nyx (`nyx-2`) and Nyx High Fidelity (`nyx-3`), vendor
  lists everywhere else: Nyx XL keeps `416x576` (right for 1080p sources at either
  profile), Hyperion keeps its 1024x1088 candidate, Proteus Nat its nine. This is the
  daily profile — Nyx HF for denoise, Nyx XL for 1080p sources, the rest 4K-tuned.

Measurements behind these numbers, including the 4K sweep and the 3080 Ti outlier
analysis, are in [`docs/PERFORMANCE.md`](docs/PERFORMANCE.md) section 10.

## Verify the result

Build the probes and compare the guest bridge against the host driver:

```bash
cd "$REPO/probe"
for p in attrdump gputest cudartprobe nvrtcprobe dxgiprobe; do
    clang -xc --target=x86_64-w64-mingw32 -isystem /usr/x86_64-w64-mingw32/include \
          -I. "$p.c" -o "$p.exe"
done
cd native
clang -xc attrdump.c -o attrdump -ldl
clang -xc native_gputest.c -o native_gputest -ldl
```

Run them with the patched Wine after stopping any app instance (`wineserver -k`), for example:

```bash
cd "$WINE"
WINEPREFIX="$WINEPREFIX" ./wine "$REPO/probe/cudartprobe.exe"
```

Expected: `cudaRuntimeGetVersion -> 12080`, `cudaGetDeviceCount -> 0 (count 1)`, device name
`NVIDIA GeForce RTX 5070`; `gputest.exe` prints `VERIFY: 1024/1024 elements correct` and
`RESULT: PASS`; `nvrtcprobe.exe` prints PTX beginning `// Generated by NVIDIA NVVM Compiler`.

In the app, open **Process -> Benchmark** (Ctrl+B) and let every row finish, then run a short
export and check the file with the bundled `ffprobe.exe`. Expected benchmark and export output
is described in [`docs/SETUP.md`](docs/SETUP.md) section 8.

## Known issues

* The engine's DirectML provider drops the D3D device when `tvai_up` uses more than one model
  instance; patch 0006 forces `instances=0`, which is what makes the benchmark complete.
* Aion 16X Slowmo can still crash intermittently (observed exit codes 0, 5, 0 across three
  runs); patch 0006 retries an entry three times before reporting ERR.
* Startup occasionally dies after ~4 s with `double free or corruption (!prev)` during the
  model-download check; relaunching works and no data is lost.
* AV1 sources showed a black preview viewport and the same frame in every scrub-strip
  thumbnail: the vendor `avcodec-61.dll` has no software AV1 decoder, FFmpeg 7.1's native
  one is hardware-only, and `hwdec=auto-safe` cannot fall back under Wine.
  [`tools/rebuild-preview-dlls.sh`](tools/rebuild-preview-dlls.sh) rebuilds the 61-series
  player DLLs with libdav1d and zlib; `--hw` adds NVDEC/NVENC so `hwdec=auto-safe` selects
  `av1-nvdec-copy` and falls back to libdav1d on GPUs without AV1 decode. See
  [`docs/preview-av1-decode.md`](docs/preview-av1-decode.md). Export (62-series DLLs) is
  unaffected.
* Hardware decode and encode need the vendored `nvcuvid` and `nvencodeapi64` modules: the
  bundled ffmpeg loads separate `nvcuvid.dll`/`nvEncodeAPI64.dll`, which `nvcuda` does not
  provide. `make -C nvcuvid WINE=...` and `make -C nvencodeapi64 WINE=...` build them, and
  the prebuilt packages ship them. Verified at the ffmpeg level: AV1 NVDEC is bit-exact
  against libdav1d, and `h264_nvenc`/`hevc_nvenc`/`av1_nvenc` encode 1080p with 100% GPU
  encoder utilisation; the app's own preview player selects `av1-nvdec-copy`. The app's UI
  has since exported Starlight in all three codecs through those encoders (H.264 High, HEVC
  Main and AV1 Main at 1920x1080, verified with the host `ffprobe`). Log-encoded
  EXR output via `zscale` also fails; FFV1, ProRes and EXR output are verified.
* torch on the GPU works through the bridge. `torch_cuda.dll` (torch 2.7.0+cu128) carries a
  statically linked CUDA 12.8 runtime, but every driver entry point still goes through
  `nvcuda.dll`, so the bridge sees the whole path. The first blocker was the
  `c693336e-1121-df11-a8c3-68f355d89593` driver export table: the bridge answered it with a
  zero-filled worker block, and the CUDA 12 launch path keeps device properties at worker+8
  and its kernel registry at worker+0x28/+0x38, so the registry looked empty and every
  launch fell back to `cuKernelGetFunction(host_stub)` and failed with `invalid resource
  handle`. That table is now forwarded to the host driver, which serves it natively;
  `torch.randn(1024, device="cuda")` completes and returns real values under Wine. cuFFT
  then needed its context/object and object-walk tables forwarded with a SysV callback
  adapter (`RE-NOTES.md`); fp32 `torch.fft` plans now run as well.
* The Wine patches are version-specific and not upstreamed.

Troubleshooting (submenu ghosting, hidden frames, "Model not found", DirectML device removal,
benchmark ERR, stale QML cache, shifted clicks) is a table in
[`docs/SETUP.md`](docs/SETUP.md) section 9.

## Documentation map

* [`CHANGELOG.md`](CHANGELOG.md) — release history and what changed in each tag.
* [`docs/SETUP.md`](docs/SETUP.md) — reproducible setup, install, repack, launch, verification,
  troubleshooting, limitations.
* [`PATCHES.md`](PATCHES.md) — what each patch changes and how it was verified.
* [`NOTES.md`](NOTES.md) — chronological install/build journal and operational traps.
* [`RE-NOTES.md`](RE-NOTES.md) — reverse-engineering detail and the evidence behind the
  CUDA/DirectML/UI conclusions.
* [`docs/PERFORMANCE.md`](docs/PERFORMANCE.md) — measured per-model throughput, tile
  tuning methodology and the 1080p/4K profile results.
* [`docs/wine-d3d11-null-output-crash.md`](docs/wine-d3d11-null-output-crash.md) — upstream
  Wine bug report for patch 0003, with reproducer and observed outputs.
* [`docs/preview-av1-decode.md`](docs/preview-av1-decode.md) — why AV1 previews showed a
  single repeated frame, the libdav1d FFmpeg DLL rebuild, the optional NVDEC/NVENC hardware
  build and the verification of all three.

## Redistribution note

The repository must not ship vendor binaries, QML, model weights or licence material. All of
those are extracted locally from an installer you provide and stay out of version control.

## License

Project code (bridge modules, tools, patches, profiles) is LGPL-2.1-or-later, to stay
compatible with Wine. [`LICENSE`](LICENSE) carries the full text, the third-party exceptions
(the NVIDIA CUDA 12.8 headers and the FFmpeg nv-codec-headers file in `nvcuda/data/`) and the
notice that Topaz Video and its model names belong to Topaz Labs, LLC, that this project is
independent and unaffiliated, and that no vendor binary, QML, model or licence material is
distributed here.
