# Patches applied to the vendor install

The Wine-side patches (`0001`-`0004`) are stored as real `.patch` files. The
vendor-side changes (`0005`, `0006`) are stored as minimal diffs against QML
extracted locally from the installed executable; no complete vendor file,
binary or model is stored. `qml-force-visible.py` remains the earlier scripted
approach: it computes its change at run time, keeps a `.topazorig` backup next
to the file it edits and can revert.

## `qml-force-visible.py`

Forces the main window visible at construction and neutralises QWindowKit's
frameless-window agent.

```bash
TV="$WINEPREFIX/drive_c/Program Files/Topaz Labs LLC/Topaz Video"
python3 patches/qml-force-visible.py "$TV/Topaz Video.exe"                  # visible: true
python3 patches/qml-force-visible.py --no-windowagent "$TV/Topaz Video.exe" # also skip QWindowKit
python3 patches/qml-force-visible.py --revert "$TV/Topaz Video.exe"
```

### What the vendor build does

`TMainApp.qml` (two copies are linked into the executable: `qrc:/TMainApp.qml`
and the `mainapp/` module copy) declares:

```qml
ApplicationWindow {
    id: mainApp
    visible: false
    ...
    Component.onCompleted: {
        windowAgent.setup(mainApp);          // QWindowKit frameless window
        ...
        mainSettings.restoreWindow();
        // mainApp.visible = true;           <-- commented out in the shipped build
        if (constants.app.isMac && mainSettings.appWindowVisibility === Window.FullScreen)
            mainApp.showFullScreen();
        else
            mainApp.visibility = mainSettings.appWindowVisibility;
    }
}
```

The only path that shows the window on Windows is that `visibility` assignment.
The patch rewrites `visible: false` to `visible: true` (same byte count) and
blanks the dead comment line to buy back the few bytes the recompressed stream
needs, since the write is in place and every following resource keeps its offset.

### How it patches

Each QML resource is a zlib stream preceded by two big-endian `u32` fields
(compressed length + 4, inflated length). The script walks the image for streams
that inflate to text containing `id: mainApp`, verifies both size fields, patches
the text, recompresses with the smallest encoding it can find over levels,
strategies and memLevels, and writes it back only if it fits. It then re-reads
the file from disk to verify the change.

## What the patch proved, and the correction it forced

The patch applies and verifies in both copies (`verified: 2 stream(s) on disk
contain 'visible: true'`), and the running process is the patched file
(`/proc/<pid>/cmdline` and the mapped image both point at it). It still changes
nothing, and the decisive test explains why:

| test | result |
| --- | --- |
| `title: "PATCHED-LIVE-CHECK"` (same length) in both copies | no window ever carries that title |
| break the property on purpose: `constants.app.windowTitlX` | **no diagnostic at all** - a live source would log `Cannot read property 'windowTitlX'` |
| the app's own diagnostic for the same file | `qrc:/TMainApp.qml:762:5: QML DropArea ...` - line 762 of the extracted source |

The line numbers prove the shipped *source* matches what is in the resource, but
patching that source has no effect, so `Topaz Video.exe` is executing
**precompiled QML**: the resource text is there for tooling and stack traces, and
qmlcachegen bytecode is what runs. Editing QML text is therefore the wrong layer;
the compiled unit (or the QPA show path) has to be targeted.

Two earlier readings are retracted: "the `Component.onCompleted` handler aborts
before the show call" was inferred from a log line that never appears
(`console.info("TVAI_MODEL_DIR, ...")`), but the app's log captures **no** QML
console output at all (`qml:` lines: 0), so that absence proves nothing.

## What remains, with the evidence that localises it

With or without QWindowKit, **no window ever becomes visible**, and the
suppression is below QML:

| measurement | result |
| --- | --- |
| `WINEDEBUG=+win` show calls on top-level windows | none - only 0x0 helper surfaces get `show_window cmd=5` |
| `appWindowVisibility=5` (FullScreen) | Qt resizes a window to 1914x1048 (real fullscreen geometry), so the QML assignment *does* reach Qt, then nothing is mapped |
| QWindowKit neutralised (`--no-windowagent`) | unchanged |
| control probe `probe/windowtest.exe` in the same session | window is `IsViewable`, ~33 fps, 444 px change between screenshots |

So Qt creates, sizes and lays out its windows, and wine is demonstrably able to
show windows, yet no top-level ever reaches `ShowWindow`. The next step is to
instrument that call path (IAT hook on the `Qt6Gui.dll` show entry point, or a
wine-side trace of the QPA window operations), and to patch the *compiled* QML
unit rather than the source text.

## `patches/0001-msi-squash-product-code.patch`, `patches/0002-register-bridge-modules.patch`

Wine-side patches (see `README.md`), not vendor patches. They are real `.patch`
files because they modify wine sources, which is what this repository is for.

## `patches/0003-d3d11-null-output-resource-creation.patch`

Wine-side fix for a real Wine bug, with a Bugzilla-ready report in
[`docs/wine-d3d11-null-output-crash.md`](docs/wine-d3d11-null-output-crash.md).

D3D11 documents that `CreateBuffer`, `CreateTexture1D`, `CreateTexture2D` and
`CreateTexture3D` accept a NULL output pointer to validate the description and
return `S_FALSE`. Wine creates the resource and then stores through the NULL
pointer, so the documented validation call takes an access violation on write
to address 0. mpv's D3D11 renderer uses exactly this call to probe the maximum
texture dimension (`find_max_texture_dimension()` in
`video/out/d3d11/ra_d3d11.c`), so the first video frame kills any libmpv
client — this is the crash that was observed here when opening a video.

The patch adds the NULL check to all four methods. Verified with
`probe/d3d11_null_output_test.c`: unpatched `d3d11.dll` faults on write to 0
at the first NULL call (`CreateBuffer`, `device.c:4080`); patched, all nine
checks pass — NULL calls return `S_FALSE`, real calls return `S_OK`.

Rebuild and reinstall it with:

```bash
cd /home/sanjxz/work/wine-build/wine-master
git apply /mnt/aosp/Projects/topaz-linux/patches/0003-d3d11-null-output-resource-creation.patch
make -C dlls/d3d11 -j"$(nproc)"
cp dlls/d3d11/x86_64-windows/d3d11.dll \
   /home/sanjxz/Faugus/default/drive_c/windows/system32/d3d11.dll
```

## `patches/0004-winex11-visible-only-composite.patch`

Wine-side fix for the "submenus broken / clicks land on the wrong thing" symptom.
A `WS_CHILD` window has no `window_surface` of its own; its Qt content is presented
into the *toplevel's* X window by `X11DRV_client_surface_present`. The app keeps
the export page's outer HWND hidden while the inner embedded `QQuickWindow` keeps
`WS_VISIBLE` and keeps rendering, and the driver composited those frames into the
main window anyway - so a closed page stayed visible and swallowed no input (every
click hit-tested to the main window).

The patch adds the visibility guard at the top of the present function:

```c
if (!NtUserIsWindowVisible( hwnd )) return;
```

```bash
cd /home/sanjxz/work/wine-build/wine-master
git apply /mnt/aosp/Projects/topaz-linux/patches/0004-winex11-visible-only-composite.patch
make -C dlls/winex11.drv -j"$(nproc)"
cp dlls/winex11.drv/winex11.so /usr/lib/wine/x86_64-unix/winex11.so   # or your install path
```

## `patches/0005-qml-container-repaint.patch` (QML repack workflow)

Wine no longer composites the hidden window (0004), but the last frame it presented
stays in the toplevel until the main `QQuickWindow` renders again. The QML side must
call `QQuickWindow::update()` when a `WindowContainer` hides - Qt 6 has no
`QQuickItem.window` property, so the attached `Window.window` is used:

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

The same handler is applied to the trimmer container. The patch also carries the
queue-index guards (`outputModel.get(index)` can be `undefined` while the queue
loads) and the `[exports]` debug `console.info` lines used to verify the flow.

### Repack procedure

```bash
TV="$WINEPREFIX/drive_c/Program Files/Topaz Labs LLC/Topaz Video"
# 0005 touches both trees; 0006 adds /workflows/ (see below)
python3 -I tools/qrc_extract.py "$TV/Topaz Video.exe.topazorig" extract /startup/ out/
python3 -I tools/qrc_extract.py "$TV/Topaz Video.exe.topazorig" extract /videomanager/ out/
cd out && patch -p1 < /path/to/patches/0005-qml-container-repaint.patch
cd .. && python3 -I tools/qrc_patch.py "$TV/Topaz Video.exe.topazorig" out/ "Topaz Video dbg.exe"
```

The qmlcache entries for the repacked resources **must be deleted** before launch, or
the app keeps running the previously compiled unit. The cache lives under
`drive_c/users/<prefix-user>/...`; on the Faugus-created reference prefix the user is
`steamuser`, not `$USER`.

```bash
C="$WINEPREFIX/drive_c/users/steamuser/AppData/Local/Topaz Labs LLC/Topaz Video/cache/qmlcache"
rm -f "$C/caff147790fb2e19a7d81b06c4c2b620f040e76d.qmlc" \
      "$C/8d4c6deb3f4dc60b19ef118262541c706e86a57f.qmlc" \
      "$C/64494d50044d532eab0e907d827f00874e9b78a1.qmlc"
```

The qmlc filename is the SHA-1 of `":" + <qrc path>`:
`/startup/MainPage.qml` -> `caff1477...`, `/videomanager/ExportsPage.qml` ->
`8d4c6deb...`, `/workflows/TFFBenchmarkDlg.qml` -> `64494d50...`.

### Correction to the earlier "precompiled QML" conclusion

The section above concluded that patched QML text has no effect because the app
executes precompiled units. That was a stale-cache artefact, not a property of the
build: the app compiles the QML sources from the RCC on first run and caches the
result per user under `AppData/Local/.../qmlcache`. Delete the cache entry and the
patched source runs - the `[exports]`/`[trimmer]` console lines in the app log come
from exactly that path. Patching the QML resource and clearing the cache is the
working layer.

## `patches/0006-qml-benchmark-instances.patch`

Benchmark-only QML repack for `workflows/TFFBenchmarkDlg.qml`, applied in the same
tree as 0005:

* For both `tvai_up` and `tvai_fi`, force `instances=0` in the device settings string.
  Under Wine the engine's DirectML provider drops the D3D device
  (`DXGI_ERROR_DEVICE_REMOVED`, ffmpeg exit 3) when `tvai_up` runs with multiple model
  instances. `DenoiseFilter`/`MotionDeblurFilter` already use the single-instance path on
  this build.
* Retry a benchmark entry up to three times when ffmpeg and the process both report a
  non-zero status. The engine can die with an access violation on some models (Aion 16X
  Slowmo in particular); that is a crash, not a measurement. A persistent failure still
  reports ERR after the third retry.
* Reset the per-entry retry map in `_prepCommands()` and show `instances=0` in the
  settings line.

Apply and cache handling are the same as 0005; extract `/workflows/` as well and delete
`64494d50044d532eab0e907d827f00874e9b78a1.qmlc` (`sha1(":/workflows/TFFBenchmarkDlg.qml")`).

Verified in the reference session by the benchmark dialog: every row produces a result (fps
values for the working models, ERR for Aion after its retries), and the processing settings
line reads `instances: 0`. Separate runs of the Aion 16X Slowmo model gave exit codes 0, 5
and 0.
