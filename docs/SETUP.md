# Setup guide: Topaz Video 1.7.2 on Arch/CachyOS under Wine 11.22

This guide reproduces the working installation on the reference machine: Arch/CachyOS
x86_64, NVIDIA RTX 5070 (`10de:2f04`), NVIDIA driver 620.73.04, a locally built Wine 11.22,
and the prefix `~/Faugus/default`.

It covers, in order: host packages, the vendor payload, the patched Wine build, the CUDA
bridge modules, prefix and MSI installation, the QML repack, launch, verification,
troubleshooting and known limitations.

Conventions:

```bash
export REPO=/mnt/aosp/Projects/topaz-linux
export WINE=$HOME/work/wine-build/wine-master
export WINEPREFIX=$HOME/Faugus/default
```

`run-topaz.sh` hardcodes the last two paths. If you choose different ones, edit the script.
Commands run in `bash`; no step needs root except the optional system-wide Wine install.

Two labels are used below:

* **Documented** — the command or fact comes from a file in this repository.
* **Derived** — the command is a direct application of a documented fact but was not itself
  copied from a repository script. These are also listed in section 11.

## 1. Host prerequisites

Packages used on the reference machine (documented in the old README and `NOTES.md`):

```bash
sudo pacman -S --needed base-devel ccache python clang lld mingw-w64 autoconf \
    msitools p7zip proxychains-ng winetricks tesseract tesseract-data-eng \
    xorg-xwininfo xdotool imagemagick cuda
```

What each group is for:

| Package | Use |
|---|---|
| `base-devel`, `ccache` | Wine build; ccache is optional but keeps rebuilds cheap. |
| `mingw-w64` | Cross-compiles the PE side of the bridge DLLs. Provides both `i686-w64-mingw32-gcc` and `x86_64-w64-mingw32-gcc`. |
| `autoconf` | Regenerates `configure` after patch 0002 edits `configure.ac`. |
| `msitools` | `msiinfo`, `msidump` for inspecting the MSI and its custom actions. |
| `p7zip` | `7z` extracts the NSIS installer and is preferred by `qrc_patch.py` for the tight QML recompression. |
| `proxychains-ng` | Optional; only if installer egress must go through a local SOCKS proxy. |
| `winetricks` | Installs `vcrun2022`, which the MSI custom action DLL needs. |
| `tesseract`, `xorg-xwininfo`, `xdotool`, `imagemagick` | Screen/window measurement and input used during the investigation; not needed to run the app. |
| `cuda` | Host CUDA toolkit: `nvcc`, `libnvrtc.so.13`, and the headers used to regenerate the bridge ABI. |

The host NVIDIA driver package (here `nvidia-utils 620.73.04`) provides
`/usr/lib/libcuda.so.1`, which the `nvcuda` bridge `dlopen`s. `cuda` does not provide that
driver library.

The CUDA runtime used by the `cudart` bridge is **not** taken from the host toolkit: it is
CUDA 12.8, fetched from the pinned pip wheel by `cudart/fetch_sdk12.sh` in section 4. The
host toolkit is 13.5 on the reference machine, and CUDA 13 changed `cudaDeviceProp`.

Disk and time: the extracted payload is about 1.4 GB; the MSI downloads about 3.0 GB of
neuroserver dependencies and extracts about 11 GB under the install directory; model weights
are fetched per model on first use. Allow for that plus the Wine build.

**Not verified:** this package list is the set used on the reference machine, not a minimal
or exhaustive dependency list. Wine's `configure` reports anything else it needs.

## 2. Obtain and extract the vendor installer

Topaz Video is commercial software. Obtain the 1.7.2 installer through your own licence. The
installer, the extracted payload, the application binaries, the QML and the model weights are
**not** part of this repository and must not be redistributed. `.gitignore` excludes
`payload/`, `Binary/`, `Icon/`, `qml-dump/`, `msidump/` and other vendor extracts.

The installer is an NSIS bootstrapper that contains an MSI plus an uncompressed `PFiles/`
payload tree. Extract it with `7z`; do not run the bootstrapper:

```bash
mkdir -p "$REPO/payload"
7z x -o"$REPO/payload" "$HOME/Downloads/Topaz.Video.v1.7.2/Topaz.Video.v1.7.2.exe"
```

Expected layout (sizes from the reference installer):

```text
payload/
  TopazVideo.msi                 4,612,096 bytes
  PFiles/                        external, uncompressed MSI source tree
  System64/                      VC++ runtime DLLs
  Topaz Labs LLC/Topaz Video/    model descriptors and presets
  .nuke/topaz_video_ai/          Nuke integration menu
  Inter-*.ttf
```

Why the tree must stay together: the MSI's File table references files as external
uncompressed sources under `PFiles\...`. Installing from a lone copied MSI fails at
`InstallFiles` with error 3 (`ERROR_PATH_NOT_FOUND`). This is documented in `NOTES.md`
"Trick 5".

## 3. Build Wine 11.22 with patches 0001-0004

### 3.1 Source and revision

The verified build is Wine 11.22 at commit
`c9afae1540f7a0a59600862bacc76e1825455391` (the commit is recorded in
`docs/wine-d3d11-null-output-crash.md`; `./wine --version` on the reference build prints
`wine-11.22`).

For an exact reproduction, use a full clone and check out that commit:

```bash
mkdir -p "$(dirname "$WINE")"
git clone https://gitlab.winehq.org/wine/wine.git "$WINE"
cd "$WINE"
git checkout c9afae1540f7a0a59600862bacc76e1825455391
```

A shallow clone of current master also works if the four patches still apply, but master
moves and the patches are version-specific:

```bash
mkdir -p "$(dirname "$WINE")"
git clone --depth 1 https://gitlab.winehq.org/wine/wine.git "$WINE"
```

### 3.2 Apply the Wine-side patches

```bash
cd "$WINE"
git apply "$REPO/patches/0001-msi-squash-product-code.patch"
git apply "$REPO/patches/0002-register-bridge-modules.patch"
git apply "$REPO/patches/0003-d3d11-null-output-resource-creation.patch"
git apply "$REPO/patches/0004-winex11-visible-only-composite.patch"
```

What each one does is in `PATCHES.md`. In short: 0001 makes product-code-filtered MSI
enumeration work, 0002 registers the three bridge DLLs with the Wine build, 0003 fixes a
D3D11 NULL-output crash, and 0004 stops hidden child windows from being composited into the
toplevel.

### 3.3 Copy the bridge modules into the Wine tree

Wine builds a DLL from a directory named after the module. The project copies are the
source of truth; the Wine-tree copies are what actually compile.

```bash
cd "$WINE"
cp -r "$REPO/nvcuda" dlls/nvcuda
cp -r "$REPO/nvrtc"  dlls/nvrtc64_130_0
cp -r "$REPO/cudart" dlls/cudart64_12
rm -rf dlls/nvcuda/__pycache__ dlls/nvrtc64_130_0/__pycache__ dlls/cudart64_12/__pycache__
```

The directory names are not cosmetic: the loader derives the unix library name from the DLL
name (`nvcuda.dll` -> `nvcuda.so`), and `UNIXLIB` in each `Makefile.in` must match. Patch 0002
adds the three directories to `configure.ac`.

### 3.4 Configure and build

```bash
cd "$WINE"
autoconf -f
CC="ccache gcc" CXX="ccache g++" ./configure --disable-tests \
    --host=x86_64-pc-linux-gnu --build=x86_64-pc-linux-gnu \
    --enable-archs=x86_64
make -j"$(nproc)"
```

Build x86_64 only. The prefix is 64-bit, and the bridge modules do not compile for i386:
`nvcuda/pe/nvcuda.c` uses 64-bit pointer constants in its export table, which i686 rejects
with "initializer element is not constant". Without `--host`, configure can infer the
machine's default, build a 32-bit loader and then refuse the 64-bit prefix:

```text
wine: '/home/sanjxz/Faugus/default' is a 64-bit installation,
      it cannot be used with a 32-bit wineserver.
```

Verify the configure result before building, and the Wine version after it:

```bash
grep "PE_ARCHS" config.log | tail -2       # before make: expect PE_ARCHS=' x86_64'
./wine --version                            # after make: expect wine-11.22
```

If you change architecture options after a build, run `make clean` first; otherwise i386 host
objects remain and the link fails with an architecture mismatch (documented in `NOTES.md`).

### 3.5 NVENC and NVDEC modules (optional)

Hardware encode and decode are not part of the `nvcuda`/`cudart`/`nvrtc` bridges: the bundled
ffmpeg loads `nvEncodeAPI64.dll` and `nvcuvid.dll` separately. The `nvencodeapi64/` and
`nvcuvid/` directories are winelib modules that dlopen the host `libnvidia-encode.so.1` and
`libnvcuvid.so.1`. Build them against the same tree after the build above; the Makefiles
build the winelib import libraries they need through their `wine-implibs` prerequisite:

```bash
make -C "$REPO/nvencodeapi64" WINE="$WINE"
make -C "$REPO/nvcuvid" WINE="$WINE"
```

`run-topaz.sh` adds both `out/` directories to `WINEDLLPATH` when they exist. `install.sh`
copies the small PE placeholders into the prefix's `system32`; for a manual setup copy
`nvencodeapi64/out/x86_64-windows/nvencodeapi64.dll` and
`nvcuvid/out/x86_64-windows/nvcuvid.dll` there yourself. Without the placeholders,
`WINEDLLOVERRIDES='nvcuvid,nvencodeapi64=b'` also forces the builtin path.

### 3.6 Incremental rebuilds

If you apply 0003 or 0004 after the initial build:

```bash
cd "$WINE"
make -C dlls/d3d11 -j"$(nproc)"
make -C dlls/winex11.drv -j"$(nproc)"
```

`PATCHES.md` also documents copying the result into the prefix and, for a system-installed
Wine, into `/usr/lib/wine`:

```bash
cp dlls/d3d11/x86_64-windows/d3d11.dll \
   "$WINEPREFIX/drive_c/windows/system32/d3d11.dll"
# only for a system-installed Wine; the in-tree launcher uses the build tree:
sudo cp dlls/winex11.drv/winex11.so /usr/lib/wine/x86_64-unix/winex11.so
```

The in-tree Wine used by `run-topaz.sh` loads the unix library from
`dlls/winex11.drv/winex11.so` and the builtin DLLs from the build tree, so the copies are not
required for that launcher. Do not mix a system Wine with an in-tree `winex11.so` from a
different revision.

### 3.7 Note on the verified Wine tree

The Wine tree on the reference machine carries additional local modifications for other
investigations (`dlls/ntdll/loader.c`, `dlls/ntdll/signal_x86_64.c`, `dlls/win32u/window.c`,
and some i386 program builds). They are **not** part of this project and are not in
`patches/`. A clean reproduction uses only patches 0001-0004.

### 3.8 Build gate

`lint.sh` checks the MSI patch shape and performs the authoritative object build:

```bash
WINE_DIR="$WINE" "$REPO/lint.sh"
```

It expects `~/work/wine-build/wine-master` by default; the `WINE_DIR` variable overrides that.
`gen_compile_commands.py` copies Wine's compile flags onto the project copies for clangd; it is
not needed to build or run.

## 4. Bridge modules: generated code and host libraries

### 4.1 What is committed

The generated ABI headers, thunks and `.spec` files are committed, so a fresh clone builds
without the CUDA headers installed. The generators are only needed when regenerating against
different headers.

| Module | Generator sequence | Outputs |
|---|---|---|
| `nvcuda` | `python3 nvcuda/parse_cuda.py` then `python3 nvcuda/gen_bridge.py` | `thunk_table.json`, `data/cuda-types.json`, `pe/nvcuda_cuda_abi.h`, `pe/nvcuda_stubs.c`, `nvcuda.spec` |
| `cudart64_12` | `CUDA_HOME=$REPO/cudart/sdk12 python3 cudart/gen_cudart.py` | `pe/cudart_abi.h`, `pe/cudart_stubs.c`, `cudart64_12.spec` |
| `nvrtc64_130_0` | `python3 nvrtc/gen_nvrtc.py` | `pe/nvrtc_bridge_abi.h`, `pe/nvrtc_stubs.c`, `nvrtc64_130_0.spec` |

`parse_cuda.py` reads `cuda.h` from `CUDA_HOME` (default `/opt/cuda`). `gen_nvrtc.py` reads
`nvrtc.h` from the same prefix. `gen_cudart.py` defaults to the vendored
`cudart/sdk12/include` tree.

Current export counts, checked from the committed specs:

```bash
grep -c '^@' "$REPO/nvcuda/nvcuda.spec"          # 602
grep -c '^@' "$REPO/cudart/cudart64_12.spec"     # 288
grep -c '^@' "$REPO/nvrtc/nvrtc64_130_0.spec"    # 27
```

If you need to rebuild only the bridge DLLs (the full build in section 3 already does this):

```bash
cd "$WINE"
make -C dlls/nvcuda -j"$(nproc)"
make -C dlls/cudart64_12 -j"$(nproc)"
make -C dlls/nvrtc64_130_0 -j"$(nproc)"
WINEPREFIX="$WINEPREFIX" ./wine wineboot -u
```

**Derived:** the directory names and module names come from each `Makefile.in`
(`MODULE`/`UNIXLIB`) and patch 0002; `wineboot -u` is the documented way to copy the
builtins into the prefix (section 5.1).

### 4.2 cudart must be generated from CUDA 12.8

This is load-bearing, not a preference. CUDA 13 deleted and reordered fields in
`cudaDeviceProp` (first divergence at field 12: `clockRate`, `computeMode`,
`maxTexture1DLinear`, ...). A bridge generated from 13.x headers hands a 12.x caller a struct
with wrong offsets, and the caller then fails with `CUDA_ERROR_INSUFFICIENT_DRIVER` or reads
garbage.

```bash
"$REPO/cudart/fetch_sdk12.sh"
CUDA_HOME="$REPO/cudart/sdk12" python3 "$REPO/cudart/gen_cudart.py"
```

`fetch_sdk12.sh` downloads `nvidia-cuda-runtime-cu12==12.8.90` (override with
`CUDART_WHEEL_VERSION`), copies four headers into `cudart/sdk12/include`, and places
`libcudart.so.12` in `$HOME/.local/lib/topaz/`. The unix side of the bridge looks there first,
then for `libcudart.so.12`, `/usr/lib/libcudart.so.12` and `/opt/cuda/lib64/libcudart.so.12`.
It deliberately does not use `libcudart.so.13`.

### 4.3 Host libraries the unix sides load

| Bridge | Search order (from the source) |
|---|---|
| `nvcuda` | `libcuda.so.1`, then `libcuda.so` |
| `cudart64_12` | `$HOME/.local/lib/topaz/libcudart.so.12`, then `libcudart.so.12`, `/usr/lib/libcudart.so.12`, `/opt/cuda/lib64/libcudart.so.12` |
| `nvrtc64_130_0` | `libnvrtc.so.13`, `libnvrtc.so`, `/opt/cuda/lib/libnvrtc.so.13`, `/usr/local/cuda/lib64/libnvrtc.so.13` |

If `libcuda.so.1` is missing, every nvcuda call returns the bridge's "library missing" code;
if the symbol is missing it returns "symbol missing". Set `NVCUDA_TRACE=1` to log every
bridged call and `NVCUDART_TRACE=1` for the runtime bridge (opt-in, from the sources).

### 4.4 ABI constraints that the generators already handle

These are the reasons the bridge is not a plain `GetProcAddress` forwarder:

* A Linux (SysV) function pointer cannot be called from PE code. Win64 and SysV use different
  argument registers, so every entry point is a PE thunk that marshals into `uint64_t` slots
  and calls the unix side through `__wine_unix_call`.
* `cuGetProcAddress` and `cuGetProcAddress_v2` must hand out **PE thunks**, never host
  addresses. They are hand-written, not generated. A forwarding stub here produces
  `cudaGetDeviceCount -> 35` ("CUDA driver version is insufficient").
* `cuParamSetf` takes a float by value, which travels in an XMM register and cannot ride an
  integer slot; it has a dedicated unix call.
* `cudaLaunchKernel` takes `dim3` by value; the PE side unpacks the three components and the
  unix side rebuilds the struct.
* `nvrtcSetFlowCallback` takes a function pointer that cannot cross the ABI boundary; it is
  deliberately not exported.
* `cuGetExportTable` hands the caller PE thunks into a mirrored host table (up to eight
  tables of 128 slots). The CUDA 12 worker table and cuFFT's context/object and object-walk
  tables are forwarded; the object-walk callback is re-entered through a SysV -> Win64 adapter.

More detail: `RE-NOTES.md` sections "nvcuda bridge", "nvrtc bridge" and "cudart64_12.dll
bridge".

## 5. Prefix and installation

### 5.1 Prefix

The reference prefix was created by Faugus and is a 64-bit Wine prefix. Reusing it keeps the
application's registry state (window geometry, model folder, GPU list). To use it:

```bash
export WINEPREFIX=$HOME/Faugus/default
cd "$WINE"
WINEPREFIX="$WINEPREFIX" ./wine wineboot -u
```

`wineboot -u` updates the prefix with the freshly built builtins, including
`nvcuda.dll`, `cudart64_12.dll` and `nvrtc64_130_0.dll`, and installs them into
`drive_c/windows/system32`. Verify:

```bash
ls -l "$WINEPREFIX/drive_c/windows/system32/nvcuda.dll" \
      "$WINEPREFIX/drive_c/windows/system32/cudart64_12.dll" \
      "$WINEPREFIX/drive_c/windows/system32/nvrtc64_130_0.dll"
```

The sizes must match the build tree under `dlls/*/x86_64-windows/`. If a prefix has an
explicit DLL override that disables `nvcuda`, remove it; the working prefix has no such
override (only a `RelayInclude` entry).

For a brand-new prefix, `wineboot -u` creates it. A new prefix will not have the vendor
registry values described below; the installer recreates the important ones.

### 5.2 VC++ runtime

The MSI's custom-action DLL (`VAIInstallerBinary`, extracted to `%TEMP%\msiXXXX.tmp`) is
MSVC-built and needs `vcruntime140.dll` and `vcruntime140_1.dll`. Without them the action
fails to load with error 126 and the install rolls back with 1603. Install the native runtime
into the prefix before installing:

```bash
cd "$WINE"
WINE="$WINE/wine" WINESERVER="$WINE/server/wineserver" \
WINEPREFIX="$WINEPREFIX" WINEDEBUG=-all winetricks -q -f vcrun2022
```

**Derived:** `NOTES.md` "Trick 2" gives this command with `/opt/wine-cachyos/bin/wine`; the
`WINE`/`WINESERVER` values above point winetricks at the in-tree build instead. This exact
invocation was not re-run while writing this guide.

If direct egress is blocked, run this winetricks step and the MSI step below through the
proxychains wrapper described in section 5.4; winetricks downloads its own payload.

### 5.3 Install the MSI

Stop any running app and wineserver first. Then, from the extracted payload:

```bash
cd "$WINE"
WINEPREFIX="$WINEPREFIX" ./wine msiexec /i \
    'Z:\mnt\aosp\Projects\topaz-linux\payload\TopazVideo.msi' \
    /qn /L*v 'C:\topaz-install.log'
echo "msiexec exit: $?"
```

`Z:` maps to `/` in a default Wine prefix. The `Z:` path above assumes the checkout is at
`/mnt/aosp/Projects/topaz-linux`; substitute your own path. If your prefix lacks `Z:`, use the
drive that points at the payload, or add one with `winecfg`.

Do **not** pass `Installed=1`. `Installed` is a private MSI property, and Wine (like Windows)
ignores private properties supplied on the command line; the `CachePackage` action's
`NOT Installed` condition still evaluates true. This correction is recorded in `NOTES.md`
"Trick 4".

Expected behaviour, in order:

1. `InstallFiles` copies from `PFiles/`.
2. The neuroserver custom action downloads
   `neuroserver/20260923.0/windows/neuroserver-deps.tar.xz` (about 3.0 GB) and
   `neuroserver.tar.xz` (about 19.7 MB), SHA-512 verifies them, extracts about 11 GB into
   `neuroserver.new`, and atomically swaps it to `neuroserver/`.
3. `CachePackage` runs `CacheInstaller`, which enumerates the product by code, finds
   `LocalPackage` and adds the source list. Patch 0001 is what makes the enumeration succeed.
4. `InstallFinalize` returns 1 and the MSI exits 0.

Its own installer log is at
`C:\ProgramData\Topaz Labs LLC\Topaz Video\logs\neuroserver-installer.log`.

Verify:

```bash
# the msiexec exit printed above must be 0
grep -cE "returned 1603|Execution halted|Rolling back" \
    "$WINEPREFIX/drive_c/topaz-install.log"                    # 0
grep -E "InstallFinalize|INSTALL. Return value" \
    "$WINEPREFIX/drive_c/topaz-install.log" | tail
ls "$WINEPREFIX/drive_c/Program Files/Topaz Labs LLC/Topaz Video/Topaz Video.exe"
du -sh "$WINEPREFIX/drive_c/Program Files/Topaz Labs LLC/Topaz Video/neuroserver"
```

Re-running the installer is cheap after a success: `version.json` matches the target, so the
neuroserver download is skipped. Do not delete `neuroserver/` unless you want the 3 GB
download again.

### 5.4 Egress through a SOCKS proxy (only if direct egress fails)

The installer needs HTTPS to the vendor's servers; model weights are fetched later, on first
use (section 5.5). If direct egress is unavailable during install, route the whole Wine
process tree through a local SOCKS proxy with proxychains-ng. The checked-in example is
`proxy.conf.example`:

```bash
cp "$REPO/proxy.conf.example" "$HOME/.config/proxychains-topaz.conf"
# edit the [ProxyList] line if your SOCKS endpoint is not 127.0.0.1:2080
```

The `localnet 127.0.0.0/255.0.0.0` and `localnet ::1/128` lines are essential. Without them,
wineserver's own loopback IPC is proxied and every new Wine process hangs in
`unix_wait_for_peer`.

```bash
cd "$WINE"
proxychains4 -q -f "$HOME/.config/proxychains-topaz.conf" \
    "$WINE/wine" msiexec /i \
    'Z:\mnt\aosp\Projects\topaz-linux\payload\TopazVideo.msi' \
    /qn /L*v 'C:\topaz-install.log'
```

Operational points from `NOTES.md` "Trick 1":

* proxychains is TCP-only; UDP/QUIC would leak. The installer used TCP/443 only.
* Prove interception by pointing the config at a dead port; the client must fail instantly.
  Strip `HTTP_PROXY`/`HTTPS_PROXY` from the environment when testing, or curl proxies itself
  and the test passes even with a dead chain.
* After a proxychains-run installer, the prefix's wineserver has inherited
  `libproxychains4.so`. Kill it before running anything else:

```bash
WINEPREFIX="$WINEPREFIX" "$WINE/server/wineserver" -k
```

Never launch the application itself through proxychains. `run-topaz.sh` deliberately does not.

### 5.5 ProgramData, models and registry

The installer/application keeps its data under the prefix:

```text
drive_c/ProgramData/Topaz Labs LLC/Topaz Video/
  models/        model descriptors (*.json) and downloaded weights (*.tz3)
  presets/
  logs/          neuroserver-installer.log and application logs
```

The model folder is recorded in the user registry under
`HKCU\Software\Topaz Labs LLC\Topaz Video`:

```text
"veaiDataFolder"        = "C:\ProgramData\Topaz Labs LLC\Topaz Video\models\"
"veaiDataFolderDefault" = "C:\ProgramData\Topaz Labs LLC\Topaz Video\models"
```

Weights are fetched per model on first use by the app itself. A descriptor without its weight
is normal before the first run of
that model.

### 5.6 Saved window geometry

The app restores `appWindowPosX/Y`, `appWindowWidth/Height` and `appWindowVisibility` from
`HKCU\Software\Topaz Labs LLC\Topaz Video` on every launch. A saved rectangle that is partly
off-screen can leave Wine's cached window rect out of sync and make every click land away
from its target. If that happens, reset the position to an on-screen value while the app and
wineserver are stopped:

```bash
cd "$WINE"
for v in appWindowPosX appWindowPosY; do
    WINEPREFIX="$WINEPREFIX" ./wine reg add \
        'HKCU\Software\Topaz Labs LLC\Topaz Video' /v "$v" /t REG_DWORD /d 100 /f
done
```

**Derived:** `NOTES.md` "Shifted clicks" records that the saved rect was reset to `(100,100)`
and that this restored correct hit-testing. The `reg add` commands are the direct way to
write those two values.

## 6. QML repack (patches 0005 and 0006)

The vendor executable embeds its QML as Qt resource (RCC) entries. `tools/qrc_extract.py`
reads them and `tools/qrc_patch.py` writes changed entries back into a copy of the executable.
Patches 0005 and 0006 are applied to the extracted tree and then repacked. No vendor QML is
stored in this repository; only the diff is.

What the two patches do:

* **0005** adds a hide handler to the two `WindowContainer`s (exports page and trimmer) that
  calls `Window.window.update()` so the main window repaints over the last frame left by the
  hidden child; it also adds queue-index guards while the export queue loads. This complements
  Wine patch 0004: 0004 stops the hidden child from being composited, 0005 repaints the stale
  area.
* **0006** forces `instances=0` in the benchmark's `tvai_up`/`tvai_fi` device settings,
  because the engine's DirectML provider drops the D3D device (`DXGI_ERROR_DEVICE_REMOVED`,
  ffmpeg exit 3) when multiple model instances run under Wine. It also retries a crashed
  benchmark entry up to three times before reporting ERR.

### 6.1 Stop the app and keep a pristine copy

```bash
"$REPO/run-topaz.sh" --stop || true
TV="$WINEPREFIX/drive_c/Program Files/Topaz Labs LLC/Topaz Video"
if [ ! -f "$TV/Topaz Video.exe.topazorig" ]; then
    cp -p "$TV/Topaz Video.exe" "$TV/Topaz Video.exe.topazorig"
fi
```

`Topaz Video.exe.topazorig` is the pristine vendor executable. If it already exists, keep it;
do not overwrite it with an already-patched file. If in doubt, reinstall the MSI to recover a
pristine executable before repacking.

`run-topaz.sh --stop` matches the `Topaz Video.exe` name; if you launch the repack under the
`Topaz Video dbg.exe` name, stop that process explicitly before overwriting anything.

### 6.2 Extract the three subtrees that the patches touch

```bash
rm -rf "$REPO/work/qml-repack"
for d in startup videomanager workflows; do
    python3 -I "$REPO/tools/qrc_extract.py" "$TV/Topaz Video.exe.topazorig" \
        extract "/$d/" "$REPO/work/qml-repack"
done
```

`work/` is gitignored. The extraction prints how many entries matched and how many were
zlib-compressed. Both tools locate the three RCC arrays automatically: `tools/rcc_scan.py`
scans the executable for the `qRegisterResourceData` call sites, validates each candidate
against the resource tree and name hashes, and scores them by the known QML anchors
(`/startup/MainPage.qml`, `/videomanager/`, `/workflows/`); the chosen bases and score
breakdown are printed to stderr. On Topaz Video 1.7.2 this selects tree=18683968
(0x11d1840), names=18666096 (0x11cd270), data=956368 (0xe97d0), version 3.
`--tree/--names/--data` remain available as an explicit fallback. A future build with
different codegen or anchors fails with a clear "could not locate the RCC arrays" error;
`tools/rcc_scan.py <exe> --all` diagnoses the candidates.

### 6.3 Apply the QML patches

```bash
cd "$REPO/work/qml-repack"
patch -p1 < "$REPO/patches/0005-qml-container-repaint.patch"
patch -p1 < "$REPO/patches/0006-qml-benchmark-instances.patch"
```

Both patches report the files they changed. If `patch` rejects a hunk, the extracted QML is
not the 1.7.2 revision these patches were made against; do not force it.

### 6.4 Repack into the installed executable

```bash
cd "$REPO"
python3 -I tools/qrc_patch.py "$TV/Topaz Video.exe.topazorig" \
    "$REPO/work/qml-repack" "$TV/Topaz Video.exe"
```

The default mode recompresses every data entry, lays the data region out sequentially and
repoints each file node; it prints how many bytes of the region are free. It exits non-zero if
the repacked region would overflow the space before the names section. `--inplace` exists but
is only for a change that fits the original slot; the 0005 additions generally do not.

Safety:

* The input is read into memory before the output is written. Writing the output over the
  installed executable is therefore safe with respect to the input, but stop the app first so
  Wine does not hold the image mapped.
* The operation changes only the resource data region and the file-node offsets; the PE code
  and the file size are unchanged.
* Keep `Topaz Video.exe.topazorig`. It is the only easy way to revert or to apply a future
  repack cleanly.

To keep the vendor executable untouched, write the output to a new name instead:

```bash
python3 -I tools/qrc_patch.py "$TV/Topaz Video.exe.topazorig" \
    "$REPO/work/qml-repack" "$TV/Topaz Video dbg.exe"
```

Then launch `Topaz Video dbg.exe` directly (section 7). `run-topaz.sh` launches
`Topaz Video.exe`, so if you use the `dbg` name either edit the launcher's `APP` variable or
replace `Topaz Video.exe` as above.

### 6.5 Delete the stale QML cache

Qt compiles QML from the RCC on first run and caches each unit per user as
`sha1(":" + qrc-path) + ".qmlc"` under:

```text
$WINEPREFIX/drive_c/users/<prefix-user>/AppData/Local/Topaz Labs LLC/Topaz Video/cache/qmlcache/
```

On this prefix `<prefix-user>` is `steamuser` (Faugus created it); a prefix created by
`wineboot` uses your Unix user name. Check with `ls "$WINEPREFIX/drive_c/users"`.

If the app ran before the repack, the cached unit still contains the old QML and the patch
appears to do nothing. Delete the three entries:

```bash
C="$WINEPREFIX/drive_c/users/steamuser/AppData/Local/Topaz Labs LLC/Topaz Video/cache/qmlcache"
rm -f "$C/caff147790fb2e19a7d81b06c4c2b620f040e76d.qmlc" \
      "$C/8d4c6deb3f4dc60b19ef118262541c706e86a57f.qmlc" \
      "$C/64494d50044d532eab0e907d827f00874e9b78a1.qmlc"
```

The three keys are:

| QRC path | sha1(":" + path) + `.qmlc` |
|---|---|
| `/startup/MainPage.qml` | `caff147790fb2e19a7d81b06c4c2b620f040e76d.qmlc` |
| `/videomanager/ExportsPage.qml` | `8d4c6deb3f4dc60b19ef118262541c706e86a57f.qmlc` |
| `/workflows/TFFBenchmarkDlg.qml` | `64494d50044d532eab0e907d827f00874e9b78a1.qmlc` |

Recompute a key for any other resource with:

```bash
python3 -I -c 'import hashlib,sys; print(hashlib.sha1((":" + sys.argv[1]).encode()).hexdigest() + ".qmlc")' /startup/MainPage.qml
```

If the app has never run, the cache directory does not exist and there is nothing to delete.
As a fallback, deleting all `*.qmlc` in that directory is safe: they are compiled caches and
are regenerated. Do not delete the rest of the user data directory.

### 6.6 Verify the repack took effect

```bash
md5sum "$TV/Topaz Video.exe" "$TV/Topaz Video.exe.topazorig"    # must differ
```

At runtime, the app log (under `AppData/Roaming/Topaz Labs LLC/Topaz Video/logs/`) shows the
0005 `[exports]`/`[trimmer]` console lines when the containers are created and hidden, and
0006 prints `[benchmark] ... crashed ..., retry N` when it retries an entry. Absence of those
lines after a repack means the app is running a different executable or a stale cache.

## 7. Launch

```bash
"$REPO/run-topaz.sh"          # foreground; Ctrl-C to quit
"$REPO/run-topaz.sh" --stop   # stop app, crashpad and the prefix's wineserver
```

What the script sets:

| Variable | Value | Reason |
|---|---|---|
| `WINEPREFIX` | `$HOME/Faugus/default` | The installed prefix. |
| `WINEDEBUG` | `-all` unless overridden | Quiet default; `WINEDEBUG=+loaddll ./run-topaz.sh` still works. |
| `WINE_D3D_CONFIG` | `renderer=vulkan` | Wine's GL backend guesses the card and reports a GTX 470; Vulkan reports `10de:2f04`. |
| `QSG_RHI_BACKEND` | `opengl` unless `QT_QUICK_BACKEND` is set | The OpenGL RHI repaints on interaction; D3D11 and software go stale. |
| `PYTORCH_CUDA_ALLOC_CONF` | `expandable_segments:True` unless overridden | Starlight's VAE encoder fragments a 12 GB card once the desktop holds a few GiB; expandable segments remove the contiguous-block requirement. An empty value disables it. |
| `WINEDLLPATH` | `nvencodeapi64/out` and `nvcuvid/out` when built | Fakedll pairs for NVENC/NVDEC; added only when the `.so` files exist. |
| `QT_QPA_PLATFORM` | unset | The KDE session exports a Linux Qt plugin list that Windows Qt cannot use. |

Equivalent manual launch:

```bash
cd "$WINE"
unset QT_QPA_PLATFORM
env WINEPREFIX="$WINEPREFIX" WINEDEBUG=-all \
    WINE_D3D_CONFIG=renderer=vulkan QSG_RHI_BACKEND=opengl \
    PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True \
    ./wine 'C:\Program Files\Topaz Labs LLC\Topaz Video\Topaz Video.exe'
```

If you installed the repack under the `dbg` name, substitute
`'C:\Program Files\Topaz Labs LLC\Topaz Video\Topaz Video dbg.exe'`.

Do not wrap the app in `timeout`: killing the client leaves dead-client windows on screen.
Use `run-topaz.sh --stop`, which kills `Topaz Video.exe`, `crashpad_handler` and the
prefix-scoped wineserver.

For headless Xvfb captures only, `QT_QUICK_BACKEND=software` is still honoured as an
override. It is not usable interactively on the desktop.

First-run checks:

* A window titled `Topaz Video` is mapped and the UI is fully painted.
* The app log contains `Name: NVIDIA GeForce RTX 5070`, `VRAM: 11.9404 GB` and
  `Serial 00000000000003f5` (the LUID the bridge answers from DXGI; this value is the
  reference machine's and will differ on other hardware).
* Opening and closing the Export queue restores the main UI and leaves it clickable.

## 8. Verification

### 8.1 Bridge probes

Build the PE probes (they declare their own ABI and need no CUDA headers):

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

Stop any app instance and kill the wineserver first, then run a probe:

```bash
WINEPREFIX="$WINEPREFIX" "$WINE/server/wineserver" -k
cd "$WINE"
WINEPREFIX="$WINEPREFIX" ./wine "$REPO/probe/cudartprobe.exe"
```

Expected outputs on the reference machine:

```text
# cudartprobe
cudaRuntimeGetVersion -> 0 (12080)
cudaDriverGetVersion  -> 0 (13050)
cudaGetDeviceCount    -> 0 (count 1)
cudaGetDeviceProperties -> 0 (name NVIDIA GeForce RTX 5070)

# gputest
cuCtxCreate_v2 -> rc=0
cuModuleLoadDataEx(PTX 987 bytes) -> rc=0
cuLaunchKernel(1024 threads) -> rc=0
VERIFY: 1024/1024 elements correct
RESULT: PASS

# nvrtcprobe
nvrtcVersion -> rc=0 version=13.5
nvrtcCompileProgram -> rc=0 (NVRTC_SUCCESS)
nvrtcGetPTXSize -> rc=0 bytes=723
nvrtcGetPTX -> rc=0 first line: // Generated by NVIDIA NVVM Compiler
RESULT: PASS
```

`attrdump.exe` (guest) and `probe/native/attrdump` (host) print the same device name, compute
capability and PCI attributes. `cuDeviceGetLuid` differs in provenance: the host driver does
not implement it, while the bridge answers it from DXGI (`luid=...0003f5`). `dxgiprobe.exe`
should print `vendor=10de device=2f04 name=NVIDIA GeForce RTX 5070` when
`WINE_D3D_CONFIG=renderer=vulkan` is set.

The D3D11 NULL-output regression test is separate:

```bash
x86_64-w64-mingw32-gcc -O1 -o "$REPO/probe/d3d11_null_output_test.exe" \
    "$REPO/probe/d3d11_null_output_test.c" -ld3d11
```

Patched, it prints nine `PASS` lines and `9 check(s), 0 failure(s)`; unpatched, it faults on
write to address 0 at the first NULL-output call. The full report is
`docs/wine-d3d11-null-output-crash.md`.

### 8.2 App-level checks

Read the latest main log:

```bash
LOG=$(ls -t "$WINEPREFIX/drive_c/users/steamuser/AppData/Roaming/Topaz Labs LLC/Topaz Video/logs/"*-Main.tzlog | head -1)
grep -a "Name: NVIDIA\|VRAM:\|ComputeLevel\|GPU Stuff" "$LOG" | tail
```

Expected on the reference machine:

```text
Device Id: 0 Name: NVIDIA GeForce RTX 5070 VRAM: 11.9404 GB DataType: 1 Serial: 00000000000003f5 Visible: 1 Index: 0
Serial 00000000000003f5 ComputeLevel: 1200 CUDA ID: 0 Visible: 1 Legacy: 0
GPU Stuff: ... {"computeLevel":1200,"cudaId":0,"gpuName":"NVIDIA GeForce RTX 5070",...}
```

The name, serial, LUID and capability are now all correct: the bridge answers
`cuDeviceGetLuid` from DXGI, so `aiengine` maps its D3D12 adapter to the CUDA device
(`cudaId:0`), and `computeLevel:1200` is sm_120. Inference additionally selects a TensorRT
backend from each manifest; section 10 describes the stack and `docs/PERFORMANCE.md` §10 the
measured throughput.

### 8.3 Benchmark

Open **Process -> Benchmark** (Ctrl+B). The dialog shows build and system information, the
processing settings (`Device: GPU ... instances: 0` after 0006), and a results table with rows
for Artemis, Iris, Proteus, Proteus Natural, Gaia, Gaia Animation, Nyx, Nyx Fast, Nyx XL,
Rhea, RXL, Hyperion HDR, 4X Slowmo (Apollo, Chronos, CHFast) and Aion 16X Slowmo.

A complete run gives every row a result: fps values for the working models, or `ERR` for Aion
after its three retries. The Aion failure is the known intermittent engine crash, not a
benchmark-dialog failure.
Reference numbers are machine-specific and are not recorded here as a contract. Local
evidence from the reference run is in `work/bench_done.png` and `work/bench_final.png`
(gitignored, not part of the repository).

### 8.4 Export

A short export exercises the whole render path. The reference run used:

1. Import a clip, set an in point at frame 0 and an out point at `00:00:02:00`.
2. **Export**, choose FFV1, profile 12-bit 4:4:4, container MKV, and start the export.
3. The app runs the main `ffmpeg ... tvai_up=...` pass and a cleanup mux pass, then writes
   the final file.

Verify the output with the installation's own `ffprobe.exe`:

```bash
cd "$WINE"
WINEPREFIX="$WINEPREFIX" ./wine \
  'C:\Program Files\Topaz Labs LLC\Topaz Video\ffprobe.exe' \
  -v error -count_frames -select_streams v:0 \
  -show_entries stream=codec_name,width,height,pix_fmt,nb_read_frames \
  -of default=nw=1 'Z:\path\to\export.mkv'
```

Expected for the reference 2 s export:

```text
codec_name=ffv1
width=1920
height=1080
pix_fmt=yuv444p12le
nb_read_frames=48
```

A full decode must exit 0 with no error output:

```bash
WINEPREFIX="$WINEPREFIX" ./wine \
  'C:\Program Files\Topaz Labs LLC\Topaz Video\ffmpeg.exe' \
  -v error -i 'Z:\path\to\export.mkv' -f null -
echo $?
```

The verified export was 77,239,597 bytes and decoded cleanly. ProRes 4444, ProRes Proxy and
EXR (float and half) were also verified; see `NOTES.md` "Export verification".

#### Starlight with hardware encoders

The same UI path runs a neural model: choose Starlight (`astra`, model id `slm-1`), set the
codec to H.264, HEVC or AV1 with the NVIDIA hardware encoder, and start the export. The app's
`neuroserver` child runs torch inference on the GPU; its bundled FFmpeg writes the intermediate
with `h264_nvenc`/`hevc_nvenc`/`av1_nvenc`, and the cleanup mux copies that stream to the final
file before deleting the temporary.

Reference exports (15 frames each, 1920x1080, host `ffprobe`):

| File | Stream | Encoder tag |
|---|---|---|
| `ImTheBigBad_slm_9.mkv` | h264/High 1920x1080 yuv420p | `Lavc62.29.100 h264_nvenc` |
| `ImTheBigBad_slm_10.mkv` | hevc/Main 1920x1080 yuv420p | `Lavc62.29.100 hevc_nvenc` |
| `ImTheBigBad_slm_11.mkv` | av1/Main 1920x1080 yuv420p | `Lavc62.29.100 av1_nvenc` |

All three decode with exit 0 (`ffmpeg -f null -`); the export queue reported 1m38s, 1m38s and
2m07s. On a 12 GB card keep the launcher's `PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True`
(section 7): without it the VAE encoder can OOM in plan setup when the desktop already holds a
few GiB.

### 8.5 Window measurement (optional)

When the UI looks wrong, measure the captured window instead of relying on a glance:

```bash
convert shot.png -format %c histogram:info:- | sort -rn | head
```

A blank window is essentially one colour entry; a rendered UI has thousands of text and edge
colours. This was the discriminating test between the black-window and stale-frame failures
in `NOTES.md`.

## 9. Troubleshooting

| Symptom | Cause | Fix |
|---|---|---|
| MSI returns 1603 at `CachePackage`; log says `Unable to enumerate products ... 259` | Patch 0001 missing or `msi.dll` not rebuilt | Apply 0001, rebuild `dlls/msi`, reinstall (9.1). |
| MSI fails at `InstallFiles` with error 3 | `PFiles/` is not next to the MSI | Extract the full installer and run `msiexec` on `payload/TopazVideo.msi` (section 2). |
| Custom action fails to load, `VCRUNTIME140.dll` not found, error 126 | Native VC++ runtime absent | `winetricks -q -f vcrun2022` (section 5.2). |
| Installer cannot download neuroserver | Egress blocked | Use the proxychains procedure in section 5.4. |
| Window is black, or paints once and then goes stale | Wrong Qt Quick backend | `QSG_RHI_BACKEND=opengl`; software only for Xvfb (section 7). |
| Combo boxes and menus stay invisible until a resize | D3D11 or software RHI does not repaint | Same as above. |
| GPU name reports `NVIDIA GeForce GTX 470` | Wine's GL wined3d guesses the card | `WINE_D3D_CONFIG=renderer=vulkan`. |
| `-hwaccel cuda` fails with `Cannot load nvcuvid.dll`, or `*_nvenc` reports an out-of-date driver | The `nvcuvid`/`nvencodeapi64` winelib modules are missing or not visible to the app | Build both modules (3.5), keep their PE placeholders in `system32`, and launch through `run-topaz.sh` (or set `WINEDLLPATH` to both `out/` directories). |
| Export page stays visible after closing, or clicks hit the main window | Hidden child window composited into the toplevel | Apply Wine 0004 and QML 0005, clear the QML cache (9.2). |
| Clicks land away from the pointer | Wine's cached window rect is stale, often after an off-screen restore | Reset `appWindowPosX/Y` to 100 (section 5.6, 9.3). |
| `Model not found` | Weight or descriptor missing, wrong model folder, or download blocked | Check the ProgramData models tree and `veaiDataFolder`; ensure egress; first use downloads the weight (9.4). |
| Benchmark fails with `DXGI_ERROR_DEVICE_REMOVED`, ffmpeg exit 3, when `instances=1` | DirectML drops the D3D device with multiple model instances under Wine | Apply QML 0006, which forces `instances=0`, and clear its cache (9.2). |
| A benchmark row shows `ERR` | Engine crash, Aion 16X Slowmo in particular | 0006 retries three times; rerun the benchmark. Persistent ERR on every model is a real failure, not the known flake. |
| App dies after ~4 s with `double free or corruption (!prev)` | Intermittent startup flake during the model-download check | Relaunch after `run-topaz.sh --stop`. No data is lost. |
| QML patch has no visible effect | Stale `.qmlc` cache, or the launcher started the unpatched executable | Delete the three cache entries; verify the launched exe's md5 differs from `.topazorig`; `run-topaz.sh` uses `Topaz Video.exe` (6.5, 9.2). |
| New Wine process hangs in `unix_wait_for_peer` | wineserver inherited proxychains | `wineserver -k`; do not launch the app through proxychains (5.4). |
| `LoadLibrary("nvrtc64_130_0.dll")` fails with 126 | Builtin not installed in the prefix | `wineboot -u`; check `system32` (5.1). |
| `cudaGetDeviceCount -> 35` ("CUDA driver version is insufficient") | `cuGetProcAddress` handed out a host pointer, or a generated forwarding stub replaced the hand-written one | Keep the hand-written `cuGetProcAddress`/`_v2`; regenerate only with the repository generators (4.4). |
| `cudaGetDeviceProperties` returns garbage | cudart bridge generated from CUDA 13 headers | Regenerate with `cudart/sdk12` and `fetch_sdk12.sh` (4.2). |
| Leftover black windows or two UIs | Dead-client windows and per-prefix services from a killed app | `run-topaz.sh --stop`; list window ids with `xdotool search --name 'Topaz Video'`, then query each with `xdotool getwindowpid <id>`. |
| Window appears but no AI processing happens | Models not downloaded, or the engine failed to pick a provider | Check the log for the model download and `tvai_up` command; run the benchmark first. |
| Preview viewport stays black and every scrub-strip thumbnail is the same frame, AV1 sources only | Vendor `avcodec-61.dll` has no software AV1 decoder; the preview player is opened with `hwdec=auto-safe`, and FFmpeg 7.1's native AV1 decoder is hardware-only, which fails under Wine | Rebuild and deploy the 61-series player DLLs with `tools/rebuild-preview-dlls.sh --download --deploy`; details in `docs/preview-av1-decode.md`. |

### 9.1 MSI rollback at CachePackage

Confirm the patch is present and rebuilt:

```bash
cd "$WINE"
grep -n "squash_guid" dlls/msi/registry.c | head
make -C dlls/msi -j"$(nproc)"
```

The vendor action sequence and the `259` (`ERROR_NO_MORE_ITEMS`) diagnosis are in `NOTES.md`
"Trick 4". The patch is only in the Wine build you run the MSI with; a different system Wine
will still fail.

### 9.2 Submenu ghosting and stale QML cache

Three layers must all be in place:

1. Wine 0004 in the `winex11.drv` you are running.
2. QML 0005 (or 0006 for the benchmark) in the executable you are launching.
3. No stale `.qmlc` for the repacked resources.

If the page still ghosts, check in this order: `md5sum` of the running exe, the three cache
files, then the Wine build. The app log's `[exports]` lines prove the 0005 handler ran.

### 9.3 Shifted clicks

The hit-test itself is correct when Wine's cached window rect matches the real X window
position. The common trigger is a saved off-screen rectangle restored by the app. Reset the
position as in section 5.6. Do not move the window with `xdotool` while diagnosing; moving it
through the window manager or through Wine keeps the cache in sync. The full evidence chain
is in `NOTES.md` "Shifted clicks".

### 9.4 Model not found

Check, in this order:

```bash
ls "$WINEPREFIX/drive_c/ProgramData/Topaz Labs LLC/Topaz Video/models" | head
grep -n 'veaiDataFolder' "$WINEPREFIX/user.reg"
```

The descriptors (`*.json`) come from the installer; the weights (`*.tz3`) are fetched per
model on first use. If the folder is right and the descriptor exists, run the model once with
network access and watch the log for the download. `NOTES.md` "Trick 3" and `RE-NOTES.md`
"What actually gates an in-app model run" describe the licensing and download behaviour.

### 9.5 Startup crash

The `double free or corruption (!prev)` abort happens while the model-download check thread is
querying the vendor server; it was observed twice in six launches, once with a fully stopped
wineserver, so it is not a wineserver-shutdown race. Relaunching works. Stop the old app and
server first; do not stack instances.

## 10. Known limitations

* **GPU identity vs backend.** The app builds its GPU list from `aiengine`'s D3D12/DirectML
  enumeration and maps the adapter to a CUDA ordinal through the LUID; with the bridge in
  place the GPU line reports `computeLevel:1200`, `cudaId:0`, `NVIDIA GeForce RTX 5070`.
  Inference additionally selects a TensorRT backend from each model manifest's capability
  list, and `cuGetExportTable` forwarding in the `nvcuda` bridge lets TensorRT build and load
  engines on sm_120. Measured results are in `docs/PERFORMANCE.md` §10.
* **torch/neuroserver GPU.** torch 2.7.0+cu128 (the runtime `neuroserver` embeds) carries a
  statically linked CUDA 12.8 runtime inside `torch_cuda.dll`, but every driver call still
  goes through `nvcuda.dll`, so the bridge serves it. It used to fail with `CUDA error:
  invalid resource handle` on the first kernel launch: the bridge answered the
  `c693336e-1121-df11-a8c3-68f355d89593` export table with a zero-filled worker block, and
  the CUDA 12 launch path keeps device properties at worker+8 and the kernel registry at
  worker+0x28/+0x38. The bridge now forwards that table and cuFFT's `21318c60-9714-3248-8ca6-41ff7324c8f2`
  (context/object) and `6e163fbe-b958-444d-835c-e182aff1991e` (object walk) tables: up to
  eight host tables are mirrored with 128 PE thunks each, and the object-walk callback is
  re-entered through a SysV -> Win64 adapter. `torch.randn(1024, device="cuda")`, kernel
  launches and fp32 `torch.fft` plans complete under Wine.
* **Video encoders and decoders.** The bundled ffmpeg loads separate `nvEncodeAPI64.dll` and
  `nvcuvid.dll` for NVENC and NVDEC; neither API is part of `nvcuda.dll`. Without them
  `h264_nvenc`/`hevc_nvenc` fail with "Cannot load nvEncodeAPI64.dll" and `-hwaccel cuda`
  reports "Cannot load nvcuvid.dll". The `nvencodeapi64/` and `nvcuvid/` modules in this
  repository are winelib implementations that dlopen the host `libnvidia-encode.so.1` and
  `libnvcuvid.so.1`; build them with `make -C nvencodeapi64 WINE=<tree>` and
  `make -C nvcuvid WINE=<tree>` (the release packages install them into
  `/opt/wine-topaz/lib/wine`). With them, H.264, HEVC and AV1 encode through the host GPU
  (30-frame 1080p encodes, `av1_nvenc` re-verified at 1800 frames), and AV1 NVDEC decodes
  bit-exactly against libdav1d. The app's own UI has exported Starlight in H.264, HEVC and AV1
  through those encoders (section 8.4). The preview player picks `av1-nvdec-copy` when the 61-series
  DLLs are rebuilt with `tools/rebuild-preview-dlls.sh --hw`; details in
  `docs/preview-av1-decode.md`. Direct D3D11/NVDEC interop is unavailable under Wine, so the
  copy-back hwaccel is used. `h264_mf` still fails in the external library. FFV1, ProRes 4444,
  ProRes Proxy and EXR output are verified.
* **Log-encoded image output.** `zscale` (libzimg) fails under Wine even for PNG, and feeding
  `lutrgb` into the EXR encoder fails the same way.
* **Aion 16X Slowmo.** Intermittent engine crash (exit 0, 5, 0 across three reference runs).
  0006 retries, but a run can still end with ERR.
* **Startup flake.** The double-free abort described in 9.5.
* **Trimmer repaint path.** 0005 wires the same hide handler into the trimmer container, and
  startup verifies it, but its popup is only reachable through cloud/Starlight flows and was
  not exercised end-to-end.
* **Benchmark numbers.** Machine- and version-specific; the screenshots in `work/` are local
  evidence, not committed fixtures.
* **Wine patches.** Version-specific (11.22) and not upstreamed. Applying them to a newer Wine
  may require rebasing.
* **Vendor redistribution.** The installer, application, QML and models are not in this
  repository and must not be redistributed.
* **Unverified flows.** HDR, cloud Starlight and other account/cloud features were not
  exercised; local Starlight export is verified (section 8.4).

## 11. Not scripted or not verified while writing this guide

* There is no automated install or repack script. The MSI, QML repack and cache cleanup are
  manual commands in sections 5 and 6.
* The Wine revision is pinned to `c9afae1`, fetched by SHA because the `wine-11.22` tag has
  moved. CI builds a clean tree from that commit plus `patches/0001-0004` and the three bridge
  module directories, builds the `nvencodeapi64` and `nvcuvid` winelib modules separately, and
  packages all five. The author's working tree additionally carries two opt-in
  debug hooks - `WINEPRELOAD_DLL` (`ntdll/loader.c`, `ntdll/signal_x86_64.c`) and
  `WINEFORCEVISIBLE` (`win32u/window.c`) - which are inert unless their environment variables
  are set and are not part of release builds.
* The `winetricks` command in section 5.2 is adapted from `NOTES.md` to the in-tree Wine; it
  was not re-run during this documentation pass.
* The `reg add` geometry reset in section 5.6 is derived from the reset recorded in
  `NOTES.md`; the exact commands were not re-run.
* The benchmark menu path and Ctrl+B shortcut were read from the application's UI resources;
  the reference screenshots (`work/bench_done.png`, `work/bench_final.png`) are local and
  gitignored.
* Benchmark completion and export success were verified before this documentation pass; the
  commands and expected values above come from `NOTES.md` and `RE-NOTES.md`, not from a fresh
  run performed here.
* RCC array location is automated (`tools/rcc_scan.py`, used by both repack tools) and was
  verified against Topaz Video 1.7.2; the explicit fallback and the failure mode on a future
  build are described in section 6.2.
* The exact minimum package set for a Wine build was not determined; section 1 lists the
  packages used on the reference machine.
