# Topaz Video 1.7.2 on Linux (wine-cachyos) — working notes

Host: CachyOS (Arch), wine-cachyos-opt 2:10.0.20260425 (`/opt/wine-cachyos/bin/wine`).
Prefix: `~/Faugus/default` (created by Faugus/Proton; 64-bit, wine 10.0 CachyOS).
Installer: `~/Downloads/Topaz.Video.v1.7.2/Topaz.Video.v1.7.2.exe` (NSIS 3.13 bootstrapper, 258 MiB,
contains an MSI + an uncompressed `PFiles/` payload tree — 1,783 files, 1.4 GB).

## Trick 1 — force all network through a local proxy (127.0.0.1:2080)

Wine has no per-process proxy. Use proxychains-ng as an LD_PRELOAD on the whole process tree;
it rewrites `connect()` and remote DNS, so every wine child (msiexec, CAs, the app) is covered.

    sudo pacman -S proxychains-ng
    # ~/.config/proxychains-topaz.conf
    strict_chain
    proxy_dns
    remote_dns_subnet 224
    tcp_read_time_out 30000
    tcp_connect_time_out 10000
    localnet 127.0.0.0/255.0.0.0   # keep wineserver/X11/Wayland IPC out of the proxy
    localnet ::1/128
    [ProxyList]
    socks5 127.0.0.1 2080

Launch:

    cd ~/Downloads/Topaz.Video.v1.7.2
    env WINEPREFIX=~/Faugus/default WINEDEBUG=err+all \
      proxychains4 -q -f ~/.config/proxychains-topaz.conf \
      /opt/wine-cachyos/bin/wine Topaz.Video.v1.7.2.exe

Gotchas:
- `localnet` entries are mandatory, otherwise loopback IPC gets proxied and hangs.
- Verify with `ss -tanp | grep wine` — peers must all be `127.0.0.1:2080`.
- Validity test that actually proves interception: point the config at a dead port
  (`sed 's/2080/2081/'`) and confirm the client fails instantly instead of connecting.
- Strip `HTTP_PROXY`/`HTTPS_PROXY` from the env when testing, or curl proxies itself and the
  proxychains test passes even with a dead chain (false negative).
- proxychains is TCP-only; UDP/QUIC would leak. The installer used TCP/443 exclusively.

## Trick 2 — full VC++ runtime, or the MSI custom actions cannot load

Symptom (WINEDEBUG=err+all):

    err:module:import_dll Library VCRUNTIME140.dll (which is needed by
      L"C:\users\steamuser\AppData\Local\Temp\msibdfc.tmp") not found
    err:module:import_dll Library VCRUNTIME140_1.dll (...) not found
    err:msi:__wine_msi_call_dll_function failed to load dll ... (126)
    -> InstallFinalize returned 1603 -> full rollback

Topaz's CA DLL (`VAIInstallerBinary`, extracted as `%TEMP%\msiXXXX.tmp`) is MSVC-built and
needs vcruntime140/140_1. The prefix had overrides `native,builtin` but no native files and
wine's builtin did not satisfy the load.

Fix (protontricks cannot target a non-Steam prefix — it resolves the prefix from an AppID):

    env WINEPREFIX=~/Faugus/default \
        WINE=/opt/wine-cachyos/bin/wine WINESERVER=/opt/wine-cachyos/bin/wineserver \
        WINEDEBUG=-all winetricks -q -f vcrun2022

Result: vcruntime140.dll, vcruntime140_1.dll, vcruntime140_threads.dll, msvcp140*.dll,
concrt140.dll, vccorlib140.dll present as native MS binaries in `C:\windows\system32`.
Verify with `ls ~/Faugus/default/drive_c/windows/system32 | grep vc`.
This is what made the neuroserver CA finally run (it had been silently failing).

## Trick 3 — neuroserver: 3 GB download + 11 GB extraction happens inside the MSI

The MSI's custom action downloads two archives over HTTPS and unpacks them:

    https://video-models.topazlabs.com/neuroserver/20260923.0/windows/neuroserver-deps.tar.xz  (3.0 GB)
    https://video-models.topazlabs.com/neuroserver/20260923.0/windows/neuroserver.tar.xz       (19.7 MB)

It SHA-512 verifies, extracts (98,076 entries, 11 GB) into `.../Topaz Video/neuroserver.new`,
then atomically swaps it to `neuroserver/` and writes `version.json`.
Own log: `C:\ProgramData\Topaz Labs LLC\Topaz Video\logs\neuroserver-installer.log`.

Because `version.json` then matches the target, later runs log
`Installed neuroserver version matches target; skipping runtime downloads` — no re-download.
Do not delete `.../Topaz Video/neuroserver/` if you want to avoid the 3 GB again.

Harmless noise: `[ERROR] Path component is unavailable or a reparse point: C:\users\sanjxz`
(the vendor's code probing a user path that does not exist in this prefix; it falls back to
`Program Files`).

## Trick 4 — the failed CachePackage action is a WINE BUG, not a Topaz bug

Symptom after the neuroserver CA succeeds:

    CachePackage.SetProperty  51    CachePackage = [ProductCode];[OriginalDatabase]
    CachePackage              3073  VAIInstallerBinary  CacheInstaller   (deferred DLL, no-impersonate)
    -> err:msi:execute_script ... ]CachePackage" returned 1603
    -> InstallFinalize 1603 -> rollback (app files + registry gone, only neuroserver/ survived)

**Correction to an earlier guess:** `Installed=1` on the msiexec command line does NOT skip this
action. `Installed` is a private (mixed-case) MSI property; wine (like Windows) ignores private
properties supplied on the command line, so the `NOT REMOVE AND NOT Installed` condition still
evaluated true. A bare-MSI run that seemed to get past it actually died earlier, at `InstallFiles`.
Do not rely on that; it is recorded here so nobody repeats it.

What `CacheInstaller` actually does (decompiled from the CA DLL, see diagnostics below):
1. reads `CustomActionData` = `{ProductCode};{OriginalDatabase}`, splits on `;`
2. `ExpandEnvironmentStringsA("%WINDIR%")`, ensures
   `C:\windows\Installer\DerandomizedSymbolicLinksForSourceLists`
3. `MsiEnumProductsExA(productCode, "s-1-1-0", ctx=7=ALL, index=0, ...)`  <-- fails
4. `MsiGetProductInfoExA(productCode, NULL, ctx, "LocalPackage", ...)`
5. `CreateSymbolicLinkA(<derandomized dir>\<pkg>.msi -> LocalPackage)`
6. `MsiSourceListAddSourceExA(..., dwOptions=1, szSource=<derandomized dir>, index=1)`

Its own INFO message in the MSI log named the failing call:

    Unable to enumerate products for {45F99532-D5A1-4A18-A69C-102126A9FD50}: 259

259 = ERROR_NO_MORE_ITEMS. Root cause in wine (`dlls/msi/registry.c`):
`MsiEnumProductsExW()` passes the caller's **unsquashed** product GUID straight into
`fetch_machine_product()` / `fetch_user_product()`, which `wcscmp()` it against the **squashed**
registry key names under `HKLM\Software\Classes\Installer\Products`. Those can never match, so any
product-code-filtered enumeration returns ERROR_NO_MORE_ITEMS regardless of install state.
On Windows the same call succeeds because the product is already registered
(`RegisterProduct` runs at sequence 6100, before this action at 6402).

## Trick 5 — install from the extracted payload tree, not from a bare MSI

Installing from a lone copied MSI fails at `InstallFiles`:

    err:msi:ACTION_InstallFiles Failed to copy "C:\topaz-pkg\PFiles\MediaCore\...\...aex"
      to "C:\Program Files\MediaCore\...\" (3)

Error 3 = ERROR_PATH_NOT_FOUND: the MSI's File table references an **external, uncompressed**
source tree (`PFiles\...`) that the NSIS bootstrapper drops next to the MSI in
`%TEMP%\TopazVideo\`. So the MSI and the `PFiles/` tree must be placed together:

    7z x -o<dir> Topaz.Video.v1.7.2.exe     # yields PFiles/, .nuke/, TopazVideo.msi (7z handles NSIS)

then `msiexec /i <dir>\TopazVideo.msi Installed=1`.

A usable copy of the package is also cached at `C:\windows\Installer\449b.msi`
(ProductName=Topaz Video, ProductVersion=1.7.2) — but it is only the MSI, not the payload.

## Trick 6 — the wine source patch

`dlls/msi/registry.c`, `MsiEnumProductsExW()`: squash the incoming product code before enumeration,
because the registry keys and `fetch_*_product()` comparisons are squashed:

    WCHAR squashed[SQUASHED_GUID_SIZE];
    const WCHAR *match = NULL;
    ...
    if (product)
    {
        if (!squash_guid( product, squashed )) return ERROR_INVALID_PARAMETER;
        match = squashed;
    }
    r = enum_products( match, usersid, ctx, index, &idx, ... );

Still needed after this fix (verified in source, so they should not surprise us):
- `ACTION_RegisterProduct` (seq 6100) writes `LocalPackage`, and it runs before `CachePackage`
  (6402) — so `MsiGetProductInfoExA(..., "LocalPackage")` has a value.
- `MsiSourceListAddSourceExA` is implemented in `dlls/msi/source.c`, `CreateSymbolicLinkA` in
  `dlls/kernel32/path.c`.

Build (64-bit only is enough: the MSI's Template is `x64;1033`, and we invoke msiexec on the MSI
directly instead of through the 32-bit NSIS bootstrapper):

    git clone --depth 1 https://gitlab.winehq.org/wine/wine.git wine-master
    cd wine-master && ./configure --disable-tests && make -j$(nproc)
    <prefix>/bin/wine msiexec /i <payload>\TopazVideo.msi /qn /L*v C:\topaz-final.log

## Diagnostics that paid off

- `WINEDEBUG=err+all` (not `-all`): the first rollback cause was visible only there.
- `WINEDEBUG=+msi` trace to see which script step returned the error code.
- `msiinfo export <msi> CustomAction|InstallExecuteSequence|Property` (msitools) to know exactly
  what the failing action is and whether a property can legitimately disable it.
- `ss -tnie` byte counters to prove the 3 GB really traversed the proxy.
- Vendor log at `...\ProgramData\Topaz Labs LLC\Topaz Video\logs\neuroserver-installer.log`.
- `objdump -p` on the extracted CA DLL to prove the missing imports were the VC++ runtime.
- `msidump -s -d <dir> pkg.msi` (msitools) to pull the embedded `Binary.*` streams out of the MSI,
  then `objdump -p`/IDA on `Binary.VAIInstallerBinary` — this is how `CacheInstaller` was found.
  Note `Binary.NeuroserverDownloaderBinary` is a *different* DLL (18 MB CA vs 1.3 MB) and does not
  export `CacheInstaller`; loading the wrong one wastes time.
- IDA (idalib) on `Binary.VAIInstallerBinary` at export `CacheInstaller` (0x180003990, thunk to
  0x180019390) gave the full call sequence and the exact failure paths.
- The MSI's own log (`/L*v`) records CA `MsiProcessMessage(INSTALLMESSAGE_INFO)` strings — that is
  where the real reason appeared (`Unable to enumerate products ... : 259`).

## Open items

- Whether the app itself (`mainapp.exe`) launches and can use the GPU was unverified at this
  point; both are resolved later in this journal (TensorRT inference, export and benchmark).
- `~/work/wine-build/wine-master` was started as a fallback if a wine source patch was needed;
  it became the build tree used by the rest of the journal.

## Tooling for the wine patch work (ccache + lint)

### ccache

    cd ~/work/wine-build/wine-master
    CC="ccache gcc" CXX="ccache g++" ./configure --disable-tests \
        --host=x86_64-pc-linux-gnu --build=x86_64-pc-linux-gnu \
        --enable-archs=i386,x86_64
    make -j16

Verify it is wired: `grep '^CC =' Makefile` must show `CC = ccache gcc -m64`.
Stats: `ccache -s` (cold on first build, ~65 % hits on rebuilds).

### configure arch traps (both cost a full rebuild)

1. Bare `./configure` detected `host_cpu='i386'`, produced `PE_ARCHS=' i386'` and a **32-bit
   loader**, which then refuses the prefix:

       wine: '/home/sanjxz/Faugus/default' is a 64-bit installation,
             it cannot be used with a 32-bit wineserver.

   Fix: pass `--host/--build=x86_64-pc-linux-gnu --enable-archs=i386,x86_64` explicitly, then
   confirm `host_cpu='x86_64'` and `PE_ARCHS=' i386 x86_64'` in `config.log`.

2. Switching archs without cleaning leaves i386 host-tool objects around and the link fails:

       /usr/bin/ld: i386 architecture of input file `tools/widl/hash.o' is incompatible with i386:x86-64 output

   Fix: `make clean` before rebuilding after any configure arch change.

### Linting

    ./lint.sh          # git diff --check, patch-shape asserts, no-tabs/trailing-space,
                       # and the authoritative `make dlls/msi/x86_64-windows/registry.o` gate
    ./lint.sh --clang  # bonus clang-tidy attempt (see below)

Facts worth keeping:
- `compile_commands.json` (9,410 entries) is generated by wine's `tools/makedep -C` during
  configure/make. It gives clangd the right navigation.
  Without it clangd reports phantom failures such as `'windef.h' file not found` — that is
  missing build flags, not broken code.
- Replaying a recorded compile command standalone does **not** work: a plain
  `x86_64-w64-mingw32-gcc ... -fsyntax-only dlls/msi/registry.c` replayed from the JSON fails with
  82 errors inside mingw headers even though the real build compiles the same file cleanly. Wine's
  make adds cross-compile flags that makedep does not serialize, so `make` is the gate.
- clang/clang-tidy cannot parse wine's PE sources in this environment: clang does not find Arch's
  mingw sysroot (asks for `objidlbase.h`) and otherwise reports `unknown type name 'WINBOOL'` /
  `__LONG32`. Use gcc — the same compiler the build uses.
- `.clangd` in the wine tree sets `Index: Background: Skip`; otherwise an LSP check on one file
  times out while clangd indexes the entire wine tree.

## RESULT — install + launch work (2026-11-26)

Verification, all from the patched wine (wine-11.22, in-tree build `~/work/wine-build/wine-master`):

| Check | Evidence |
|---|---|
| `msiexec` exit status | `echo $?` -> **0** (`/tmp/topaz-final3.exit`) |
| no rollback | `grep -cE "returned 1603|Execution halted|Rolling back" C:\topaz-final3.log` -> **0** |
| transaction committed | `Action ended 3:27:06: InstallFinalize. Return value 1.` / `... INSTALL. Return value 1.` |
| CachePackage CA | first install: `Action ended 2:52:04: CachePackage. Return value 1.` (the fix works); on reinstall it is correctly skipped, because its condition is `NOT REMOVE AND NOT Installed` |
| installed tree | 137 entries incl. `Topaz Video.exe` (72,408,656 B) + OFX bundle + models/presets |
| neuroserver intact | 11 GB, `version.json` still 20260923.0 |
| product registered | `[Software\Classes\Installer\Products\23599F541A5D81A46AC90112629ADF05]` + `\SourceList` + `\SourceList\Net` (written by `MsiSourceListAddSourceEx`) |
| LocalPackage resolves | `[...\UserData\S-1-5-18\Products\23599F541A5D81A46AC90112629ADF05\InstallProperties]` has `"LocalPackage"="C:\windows\Installer\bb60.msi"`, `DisplayName="Topaz Video"`, `DisplayVersion="1.7.2"` |
| vendor cache link | `C:\windows\Installer\DerandomizedSymbolicLinksForSourceLists\TopazVideo.msi?` is a wine reparse point (`user.WINEREPARSE`, tag `0xA000000C` = IO_REPARSE_TAG_SYMLINK) whose substitute name decodes to `\??\C:\windows\Installer\bb60.msi` — i.e. it points at LocalPackage as the vendor intended |
| app runs | `Topaz Video.exe` process alive with its `crashpad_handler` child, X11 windows titled "Topaz Video" (main window 1544x898) |

Launch recipe:

    cd ~/work/wine-build/wine-master
    env WINEPREFIX=/home/sanjxz/Faugus/default \
        proxychains4 -q -f ~/.config/proxychains-topaz.conf \
        ./wine "C:\\Program Files\\Topaz Labs LLC\\Topaz Video\\Topaz Video.exe"

### Quirks seen while finishing

- The vendor cache link filename literally ends in `?` (`TopazVideo.msi?`). Windows forbids `?` in names;
  wine allows it, so the CA's name landed as-is. The link itself is valid (reparse point), and the
  SourceList now points at that directory, so updates/repairs have a stable source.
- `wineserver` wedges if the app is SIGKILLed: the next `msiexec` then blocks forever in
  `unix_wait_for_peer` with an empty log. Fix: `WINEPREFIX=... server/wineserver -k`, then re-run.
  Never `pkill -f "Topaz Video.exe"` from a shell whose own command line contains the pattern —
  it matches itself and kills the shell (observed: exit 143).

### Runtime caveat (diagnosed, not yet fixed)

App log (`C:\users\sanjxz\AppData\Roaming\Topaz Labs LLC\Topaz Video\logs\*-Main.tzlog`):

    GPU Stuff: 860 windows {"computeLevel":0,"cudaId":-1,"gpuName":"NVIDIA GeForce GTX 470","gpuSize":11.94...}

`cudaId:-1` and the bogus GPU name mean no usable CUDA/GPU context inside wine; stderr shows
`MESA-EGL: warning: egl: failed to create dri2 screen` and `pci id for fd: 10de:2f04, driver (null)`.
So the UI runs, but AI model processing over CUDA is not yet verified. Next step for that:
fix the EGL/glvnd vendor selection for the wine process and re-check `cudaId` in the tzlog.

## CORRECTION + API-level proof of the vendor link (2026-11-26, later)

Earlier I recorded the vendor cache link as "`TopazVideo.msi?`" and called it a quirk. That was wrong —
the `?` is **wine's internal on-disk naming for reparse points**, not the Win32 name, and not a bug:

    dlls/ntdll/unix/file.c:3316  /* try to resolve it as a reparse point */
    dlls/ntdll/unix/file.c:3331      reparse_name[end - name] = '?';
      -> a reparse point is stored on the Unix side as "<name>?" and the lookup in
         wine_nt_to_unix_file_name() transparently retries "<name>?" when "<name>" is missing.

So from Windows' point of view the link is `TopazVideo.msi`, and it resolves. Proof (probe run under the
patched wine in the real prefix, output written to `C:\msiprobe4.txt`):

    A: MsiGetProductInfoExA(MACHINE,LocalPackage) rc=0 val=C:\windows\Installer\bb60.msi
    B: GetFileAttributesA(vendor link)=0x420 invalid=0 resolved=C:\windows\Installer\DerandomizedSymbolicLinksForSourceLists\TopazVideo.msi
    C: CreateFileA(plain name)=OPENED (reparse resolved)

`0x420` = FILE_ATTRIBUTE_ARCHIVE (0x20) | FILE_ATTRIBUTE_REPARSE_POINT (0x400).
Reading through the link gives the same bytes as LocalPackage: size 4,612,096, OLE signature `D0CF11E0`
(C:\linkprobe.txt: `LINK ... OK size=4612096 sig=D0CF11E0` / `TARGET(LocalPackage) ... OK size=4612096`).
On the host it looks like a 0-byte regular file plus `user.WINEREPARSE` xattr (tag 0xA000000C
IO_REPARSE_TAG_SYMLINK, target `\??\C:\windows\Installer\bb60.msi`) — that is a *valid* wine symlink.
Do not pass a literal `?` to wine yourself: `cmd /c copy "...\TopazVideo.msi?"` answers "Invalid name."
because the `?` is only the Unix-side storage name.

### The patch, proven from a plain API caller (not just via the vendor CA)

Probe `msiprobe3.c` (mingw, `-lmsi`), exact argument shape the Topaz CA uses — product filter,
`"s-1-1-0"`, `MSIINSTALLCONTEXT_ALL`:

    filter=Topaz ctx=ALL idx=0 rc=0   code={45F99532-D5A1-4A18-A69C-102126A9FD50} octx=4
    filter=Topaz ctx=ALL idx=1 rc=259 (ERROR_NO_MORE_ITEMS)
    filter=NULL  ctx=ALL idx=0 rc=0   code={43B0D101-A022-48F4-9D04-BA404CEB1D53} octx=4

Before the patch this call returned 259 on idx=0 (that `259` in `C:\topaz-msi2.log` was
ERROR_NO_MORE_ITEMS = "no installed product matches", which is why the vendor CA bailed out at 1603).
Now it returns rc=0 with the product code and machine context, so `MsiGetProductInfoEx` for
`LocalPackage` resolves.

## Runtime: why CUDA is absent (diagnosed, recorded)

App log line, unchanged across launches:

    Info GPU Stuff: 860 windows {"computeLevel":0,"cudaId":-1,"gpuName":"NVIDIA GeForce GTX 470","gpuSize":11.94...}

Cause, verified rather than guessed:

* host GPU is an **RTX 5070**, driver 620.73.04, `/usr/lib/libcuda.so.1 -> libcuda.so.620.73.04` present;
* wine master ships **no** CUDA DLL at all: `ls dlls | grep -iE 'nvcuda|cuda|nvapi'` -> nothing;
* the prefix explicitly disables it: `~/Faugus/default/user.reg:890: "nvcuda"="disabled"`.

So the app's CUDA probe gets "no device" (`cudaId:-1`), and the GPU name it prints is its own fallback
string, not anything wine reported. The `MESA-EGL: warning: egl: failed to create dri2 screen` /
`pci id for fd: 10de:2f04, driver (null)` lines are Mesa being asked for a driver for the NVIDIA PCI id
and having none (proprietary driver, no nouveau); they do not stop the D3D/DXGI path, and the UI renders.

Enabling GPU compute would need a *native* `nvcuda.dll` from an NVIDIA Windows driver inside the prefix
plus real `/dev/nvidia*` access — a separate project, out of scope for "install and launch". Recorded
here so it is a known limitation, not a mystery.

## One more operational trap (bit me twice)

Launching the app *through* proxychains makes the wineserver inherit `LD_PRELOAD=libproxychains4.so`;
after that, **every new wine process in that prefix hangs** in `unix_wait_for_peer` (observed:
`wine Z:\tmp\pathtest.exe` -> exit=124 with an empty log) until the app is stopped and
`server/wineserver -k` is run. Sequence that works reliably: run all wine commands first, launch the
app last; if you must start another wine process, kill the app, `wineserver -k`, run the command, relaunch.

## Running it

    /mnt/aosp/Projects/topaz-linux/run-topaz.sh          # start (foreground)
    /mnt/aosp/Projects/topaz-linux/run-topaz.sh --stop   # stop app + wineserver

The script encapsulates the two things that must not be skipped: egress only through
`127.0.0.1:2080` (proxychains), and stopping the previous app + `wineserver` first, because a
wineserver started under proxychains wedges every new wine process in `unix_wait_for_peer`.

Verified after writing it: `./run-topaz.sh` -> `Topaz Video.exe` pid 1886568, windows
`96468998` (119x34 helper) and `96469002` (1544x898 main at 1388,698), tzlog
`2026-11-26-04-00-*.tzlog` with the QML UI loaded. Screenshot of that window:
`topaz-window.png` next to these notes (1172x742 logical, 4 423 colours, dark theme).

### Trap: `ps | grep 'Topaz Video.exe'` lies during cleanup

Killed instances stay around as `<defunct>` zombies owned by the shell that launched them
(the `nohup ... &` wrapper), and `pgrep -af Topaz` then reports *only* zombies while the live
process is invisible to that pattern. Trust the window owner instead:

    xdotool search --name 'Topaz Video' | xargs -r -n1 xdotool getwindowpid

The PID that answers with a live `C:\Program Files\...\Topaz Video.exe` is the running app.

## Blank window: Qt 6 scene graph has no usable GPU backend under wine

Symptom reported: the app runs, QML loads (`TMainApp.qml`, `TabManager`, dialogs all in the tzlog),
but the window shows nothing. Not a crash and not a missing module — a *painting* failure.

Diagnosis without a working vision model, by measuring the captured window instead of looking at it:

    # default backend
    colors=2570 mean=6  stddev=24 entropy=0.123   87.8% of pixels pure #000000 (763167/869624)
    # QT_QUICK_BACKEND=software, same window and geometry
    colors=7451 mean=27 stddev=32 entropy=0.334   26%  pure black, dominant fill #1F1F1F

`convert shot.png -format %c histogram:info:- | sort -rn | head` is the discriminating tool: a blank
window is one entry; a rendered UI is a fill colour plus thousands of text/edge colours. After routing
the launch through the script (software backend) the same region measured **41 134 colours, entropy
0.379** — text, icons and panels actually drawn.

Cause: Qt 6 defaults to the D3D11/OpenGL RHI scene graph on Windows, and under wine that path gets no
usable context (`MESA-EGL: warning: egl: failed to create dri2 screen`, `pci id ... driver (null)`), so
the QML tree is constructed and animated but never rasterised.

Fix used for the Xvfb captures at the time (still honoured as an override; see the correction
below for what the live desktop needs):

    QT_QUICK_BACKEND=software        # override: QT_QUICK_BACKEND=software ./run-topaz.sh

Evidence of the working state: launcher start -> `Topaz Video.exe` pid 83542, windows 85983242 (119x34)
and 85983246 (1544x898 at 1388,698), snapshot `topaz-window.png` (1172x742 logical, 41 134 colours).

Side note: Qt writes its console logging through OutputDebugString, which `WINEDEBUG=-all` swallows
entirely — `QSG_INFO=1` and `QT_LOGGING_RULES=...` produce nothing captureable at the shell. Measure the
window, or run with the `kernelbase`/`debug` channels enabled, not with `-all`.

### Correction (live KDE session, 2026-11-27): the OpenGL RHI is the working default

The software workaround above is Xvfb-only. On the live KWin/XWayland session both the software
scene graph **and** the D3D11 RHI (`QSG_RHI_BACKEND=d3d11`) paint the first frame but never
repaint: content stays stale after clicks until the window is resized, the window shows whatever
was underneath it, and combo-box popups (the Codec dropdown) never appear. This is not a
black-window problem, so the histogram measurement above cannot see it; the giveaway is that a
1 px resize makes all the accumulated state (open menus, switched tabs) suddenly render.

The backend that repaints correctly is **OpenGL** (`QSG_RHI_BACKEND=opengl`, i.e. Qt's OpenGL
RHI over wine's WGL/opengl32, with `QT_QUICK_BACKEND` unset): every click redraws immediately and
all controls, menus and dropdowns work. `run-topaz.sh` now defaults to that configuration;
`QT_QUICK_BACKEND=software` remains an opt-in for headless Xvfb probes, where a first frame is
better than an RHI backend's no-context black window.

Two environment traps hit while diagnosing this: the KDE session exports
`QT_QPA_PLATFORM=wayland;xcb` for *Linux* Qt apps, and a Windows Qt has only the `qwindows`
plugin, so the launcher unsets it; and `WINEDEBUG=-all` hides Qt's OutputDebugString logging, so
run with `+debug` when checking which scene-graph backend Qt actually picked.

## Export verification (bundled ffmpeg 8.1 under wine)

Measured, not asserted - each file re-read with the install's own `ffprobe.exe`:

```
FFV1 lossless    out_ffv1.mkv    codec=ffv1    yuv420p     640x360 24/1
ProRes 4444      out_prores.mov  codec=prores  profile=4444  yuv444p12le 72 frames
ProRes Proxy     out_prores_proxy.mov  codec=prores profile=Proxy yuv422p10le 72 frames
EXR linear       lin_001.exr     codec=exr     gbrpf32le   color_transfer=linear   (FLOAT channels)
EXR half         half_001.exr    oiiotool: "640 x 360, 3 channel, half openexr"  (half the float file size)
```

Not available with this build, with the exact failure:

* H.264/HEVC: no software encoder is compiled in (`-encoders` has only libvpx/libvpx-vp9 and
  hardware wrappers). `h264_mf` -> "Generic error in an external library"; `hevc_mf` and
  `h264_nvenc`/`hevc_nvenc` -> EINVAL, because NVENC needs `NvEncodeAPICreateInstance` from
  `nvcuda.dll`, which the bridge does not export.
* Log-encoded image output: `zscale` (libzimg) fails under wine even writing PNG
  (`-vf zscale=t=log100` -> EINVAL), and feeding `lutrgb` into the exr encoder fails the same way.
* Vulkan compute: this ffmpeg has no Vulkan hwaccel (`-hwaccels`: cuda dxva2 qsv d3d11va d3d12va amf),
  so hardware acceleration can only mean CUDA/TensorRT through the bridge.

Resolved 2026-11-28: H.264/HEVC/AV1 hardware encode and AV1 hardware decode now work through
the vendored `nvencodeapi64` and `nvcuvid` winelib modules. See "Hardware decode and encode"
below; `h264_mf` still fails in the external library.

## Shifted clicks ("i click on something but it's not there")

Reproduced and localized. The app's mouse input is correct only while wine's cached window
rect matches the window's real X position; when they disagree by Δ, every click lands Δ away
from where it was aimed (window_from_point/`screen_to_client` subtract the cached origin;
`dlls/win32u/message.c`, `screen_to_client( msg->hwnd, &pt )`). The shift is visible at the
menu bar: at X(-90,14) a click at client (100,15) opens File instead of View - exactly the
symptom reported.

Evidence chain:

* `probe/clickprobe.c` - a plain Win32 window at X(-90,14): click at screen (200,100) arrives
  as client (286,56) = screen - client origin (-86,44). Wine's translation is right when its
  rect is right.
* `probe/guiprobe.c` - prints the app thread's GUI state, window rect, and (cross-process)
  style. With the app window at X(100,14) wine still reported `window_rect=(0,14)` - a stale
  cache, and with it the File/View swap above.
* `+x11drv` traces show the ConfigureNotify arrives (`unexpected config (100,14)...`) but
  `window_update_client_config()` bails before applying it: the top gate is
  `if (!data->managed) return 0;`, and without a WM on the probe display multiple pending
  state serials never clear. `window_update_client_config()` also refuses the *position* for
  rects that do not intersect the virtual screen at all
  (`if ((data->is_offscreen = !is_window_rect_mapped( &new_rect ))) flags |= SWP_NOMOVE;`).
  Under KWin the same gates clear normally, but any host move that wine drops leaves the
  cache stale for as long as the window lives.
* Rule confirmed both ways in the Xvfb harness: window at X(300,100) moved *through wine*
  (SetWindowPos, cache in sync) - click at client (100,15) opens View; the same window moved
  with xdotool (cache stale) - the same click opens Account. Position value is irrelevant,
  sync is everything.

What caused it in the user's session: the app restores its saved client rect on every launch
(`appWindowPosX/Y/Width/Height` under `HKCU\Software\...\Topaz Labs...`), and the saved value
was (-2650,14) in wine coordinates - 90 px left of the virtual desktop edge, i.e. an
off-screen restore that a window manager may legitimately adjust. Stored geometry is a
disaster waiting for any layout change, so the saved rect was reset to (100,100) and verified
to restore in sync (xwininfo 4,100 == wine rect 4,100) with the menu bar hit-testing correctly.

## Submenus broken: hidden child windows composited into the main window (fixed)

Symptom: the Export queue page (and any `WindowContainer`-hosted Qt window) opened, drew
correctly, but could not be clicked - input hit-tested only the main window. Wine's compositing
model explains it:

* `WS_CHILD` HWNDs never get their own `window_surface` (`get_window_surface`,
  `dlls/win32u/window.c`: `else if (is_child) needs_surface = FALSE;`). Their Qt content is
  rendered top-level in the Woodpecker window and composited into the *toplevel's whole X
  window* by `X11DRV_client_surface_present` (`dlls/winex11.drv/init.c`) via
  `NtGdiStretchBlt`. Under Wine, X windows for the page are children of a 1x1 dummy
  (0xc0001c) or absent entirely; only the toplevel (e.g. 0xe00009) is on screen and receives
  input.
* The app keeps the export page's *outer* HWND hidden (`style 0x46000000`, no `WS_VISIBLE`)
  while the *inner* embedded `QQuickWindow` HWND keeps `WS_VISIBLE` and keeps rendering.
  Qt renders windows that are invisible through a hidden ancestor; the progress countdown in
  the hidden page proved it (import/compare: inner page X content changed 126 px/6 s while
  the toplevel changed ~14 px).
* `X11DRV_client_surface_present` had no visibility check, so a hidden page's new frames were
  composited straight into the main window: visible but unclickable, exactly the reported
  "submenus broken / clicks shifted".

Fix A - wine (`dlls/winex11.drv/init.c`, `X11DRV_client_surface_present`):

```c
if (!NtUserIsWindowVisible( hwnd )) return;
```

A child whose own flag or an ancestor makes it invisible must not present into the toplevel.
Rebuild with `make -C dlls/winex11.drv -j8` -> `dlls/winex11.drv/winex11.so`.

Fix B - app QML (`tools/patchdbg/startup/MainPage.qml`): wine stops compositing the hidden
window, but the last frame it presented stays in the toplevel's buffer until the *main*
`QQuickWindow` renders again. Forcing WM_PAINT from outside does not help (Qt RHI windows do
not repaint on WM_PAINT; `RedrawWindow`/`update_now` returns OK and nothing changes - see
`tools/win_redraw.c`, kept only as a probe). The app must call `QQuickWindow::update()`:

```qml
WindowContainer {
    visible: _exportsPage.visible
    window: ExportsPage { id: _exportsPage }
    onVisibleChanged: {
        if (!visible && Window.window)
            Window.window.update()
    }
}
```

Qt 6 note: `QQuickItem` has no `window` Q_PROPERTY; use the attached property `Window.window`
(inside a `WindowContainer`, this yields the containing window). Checked `qquickitem.h` and
`qquickwindow.h` (6.10) to confirm: `QQuickWindow::update()` is a public slot.

The same handler is applied to the trimmer `WindowContainer` (`visible: _athenaTrimmer.visible`).
Its popup is only reachable through cloud-Starlight flows, so its hide path is wired and its
handler verified at startup but not exercised end-to-end; the code path is identical to the
exports container. The two *inner* overlay `WindowContainer`s (`ExportsPage.qml:306`,
`StandaloneTrimmerPopup.qml:145`) use `visible: true` constants and never hide, so they need
no handler.

Repack/cache procedure (dbg6-dbg9): `python3 -I tools/qrc_patch.py "Topaz Video.exe.topazorig"
tools/patchdbg <out.exe>`, install as `Topaz Video dbg.exe`, then delete the qmlc cache
entries keyed `caff147790fb2e19a7d81b06c4c2b620f040e76d` (`/startup/MainPage.qml`) and
`8d4c6deb3f4dc60b19ef118262541c706e86a57f` (`/videomanager/ExportsPage.qml`) under
`drive_c/users/steamuser/AppData/Local/Topaz Labs LLC/Topaz Video/cache/qmlcache/`.

Startup crash note: the app intermittently dies ~4 s in with `double free or corruption
(!prev)` while the model-download check thread is querying video-models.topazlabs.com
(the log's last lines are the ETag check, then the abort). It happened twice in six launches,
once with a fully stopped wineserver, so it is not a wineserver-shutdown race (an earlier
note claimed that; corrected). Relaunching after the abort works; no data is lost.

Verified on dbg9 (md5 ea91b206e87dfa90c5fa31b7a39a03ee):

* Open Export queue -> page renders fully over the main UI.
* Click Device/Cloud tabs -> landing is pixel-exact; the Cloud view appears with its columns.
* Close via the X -> log at close: `[exports] container visible=false win=yes` and
  `[exports] page hidden, repainting main window`; screenshot 300-400 ms later shows the main
  UI fully restored and clickable, stable at 2 s. Two full cycles reproduced.
* Startup log shows both handlers wired: `[trimmer] container visible=false win=yes` /
  `[exports] container visible=false win=yes`.

## Render pipeline verified end-to-end (short trimmed export, dbg9)

A controlled 2-second export proves the whole path works, not just frame production:

* Trim: playhead at frame 0, `Right` x47 (step-forward shortcut) -> 00:00:01:23, then the
  `]` button (tooltip "Mark out - shortcut O") sets the out point (display snapped to
  00:00:02:00). `I` marks in, `Left`/`Right` step one frame, `Space` plays (TVideoPane.qml).
* Export button -> Export Settings dialog (codec FFV1, profile 12-bit 4:4:4, container mkv,
  "Original Folder", name auto-increments: `ImTheBigBad_denoise_5`) -> Start Export.
* The app runs two ffmpeg passes:
  1. main: `ffmpeg -t 2 -ss 0 -i W:/aosp/xlam/upscale/ImTheBigBad.mkv ... tvai_up=model=nyx-3
     ... -c:v ffv1 -pix_fmt yuv444p12le ... W:/aosp/xlam/upscale/749184043.mkv`
  2. cleanup mux (`cleanupPass` in the log): copies the video stream and writes metadata
     (`videoai=Denoised`, `videoai_application=Topaz Video 1.7.2`, timestamp) to the final
     `ImTheBigBad_denoise_5.mkv`, then deletes the temp file.
* Host verification of `/mnt/aosp/xlam/upscale/ImTheBigBad_denoise_5.mkv` (77,239,597 bytes):
  `ffprobe -count_frames` -> `ffv1 1920x1080 yuv444p12le nb_read_frames=48`;
  full decode `ffmpeg -i ... -f null -` exits 0 with no error output.
* The queue row flips to the completed state ("View export - 56s elapsed"); the other rows
  are leftovers from earlier killed runs ("Recoverable error" + Retry).

Operational note: xdotool key injection into the virtual session triggers KDE's "Remote
Control" portal dialog once ("xdotool is asking to control input devices"); ticking "Always
allow apps claiming to be xdotool" makes subsequent runs silent, including
`xdotool key --repeat N`.

## AV1 preview decode fixed (2026-11-28)

Root cause: `TUtils` opens libmpv with `hwdec=auto-safe`, the vendor `avcodec-61.dll` has no
libdav1d, and FFmpeg 7.1's native AV1 decoder is hardware-only, which fails under Wine. Fixed
by rebuilding the six 61-series DLLs with libdav1d + zlib (`tools/rebuild-preview-dlls.sh`);
the export path keeps the 62-series set. Details in `docs/preview-av1-decode.md`.

## Hardware decode and encode (2026-11-28)

NVDEC and NVENC are not part of the `nvcuda` driver bridge: FFmpeg dlopens
`nvcuvid.dll` and `nvEncodeAPI64.dll`, which are separate user-mode APIs. Both are now
winelib modules vendored from SveSop's `nvenc` tree (`nvcuvid/`, `nvencodeapi64/`) that
dlopen the host driver's `libnvcuvid.so.1` / `libnvidia-encode.so.1`.

Traps hit and fixed:

* `winegcc` without `--wine-objdir` silently builds against the *system* Wine headers and
  import libraries; CI has no system Wine and died on `windef.h`. `--wine-objdir "$(WINE)"`
  adds `-I$(WINE)/include` after `-Iinclude` and suppresses the default import libs, which
  then have to be linked explicitly (`winecrt0`, `kernel32`, `ntdll`). A plain `make -C wine`
  does not build those `.a` files; the Makefiles gain a `wine-implibs` prerequisite.
* The fakedll pair is a 1.5 KB PE stub plus the ELF `.so`. LoadLibrary finds the stub via
  `WINEDLLPATH`; GetProcAddress resolves against the `.so` exports. The prefix's `system32`
  needs the stub, otherwise the load fails with "Cannot load nvcuvid.dll"; without it,
  `WINEDLLOVERRIDES='nvcuvid,nvencodeapi64=b'` forces the builtin.
* FFmpeg must be built against nv-codec-headers 13.1.15.0, the same NVENC API version the
  winelib module writes the function list with; 12.2 headers shift the offsets. The `--hw`
  flag of `tools/rebuild-preview-dlls.sh` pins that tarball.
* Under Wine there is no D3D11/NVDEC interop, so mpv's `hwdec=auto-safe` selects the
  copy-back variant (`av1-nvdec-copy`). Decode still runs on the GPU; the CPU moves NV12
  frames. On GPUs without AV1 NVDEC it falls back to libdav1d.

Verified: AV1 NVDEC is bit-exact against libdav1d (48/48 framemd5), `av1_nvenc`/`hevc_nvenc`/
`h264_nvenc` encode with 100% GPU encoder utilisation, and the vendor 8.1 export ffmpeg uses
the same modules with its untouched 62-series DLLs. Details in `docs/preview-av1-decode.md`
and `work/hw-ffmpeg/NOTES.md`.

## Starlight (astra) runs and exports through NVENC, UI-driven (2026-11-29)

The app's own UI now runs the Starlight ("astra", model id `slm-1`) model and exports it in
all three hardware codecs. The project clip is trimmed to frames 0-14 (0.58 s); each export
re-ran Astra (0.25-0.26 fps at 1080p, GPU at 90-100 %) and finished with
`TopServingErrorCode.OK`:

| Codec | Final file | ffprobe | Encoder in log |
|---|---|---|---|
| H264 | `ImTheBigBad_slm_9.mkv` | h264/High 1920x1080 yuv420p | `Lavc62.29.100 h264_nvenc` |
| H265 | `ImTheBigBad_slm_10.mkv` | hevc/Main 1920x1080 yuv420p | `Lavc62.29.100 hevc_nvenc` |
| AV1 | `ImTheBigBad_slm_11.mkv` | av1/Main 1920x1080 yuv420p | `Lavc62.29.100 av1_nvenc` |

The codec dropdown carries the nvidia variants (`h264-main-win-nvidia`, `h265-main-win-nvidia`,
`av1-win-nvidia`) from `video-encoders.json`, so picking H264/H265/AV1 in Export Settings is
enough - the command line arrives with `-c:v *_nvenc` already. The app then runs a cleanup
mux that copies the video stream, adds metadata and deletes the temp file, as in the dbg9 run.

VRAM trap: on a 12 GB card with the desktop holding ~4 GiB, Astra's VAE encoder OOMed
(`Tried to allocate 450.00 MiB ... 459.75 MiB free`, 4.35 GiB already allocated by PyTorch)
during plan setup. `expandable_segments:True` makes the same export complete - peak use
~11.7 GiB of 12.2 GiB - so `run-topaz.sh` now sets
`PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True` by default (overridable, and the
neuroserver child inherits it). The failure was fragmentation, not a real capacity shortfall,
which is why 12 GB cards can run Starlight 2/HQ and Hyperion 2 with this setting.

The UI inputs that worked in the virtual KWin session: clicks map with a 1.6x scale factor
between the 1600x900 screenshot and the 2560x1440 logical desktop; `Space` starts playback
(playhead moves, proving input reaches the app); "Preview 2s" is disabled for Starlight mini
("Preview is disabled when using Starlight mini"), so export is the only way to run the model.
QML popups sometimes stay frozen on screen after a selection - the selection itself is
applied (reopening Export shows the new codec), so rely on dialog state, not the stale popup.

See `RE-NOTES.md` for the cuFFT export-table fix that made the GPU path work.
