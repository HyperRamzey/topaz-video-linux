# AV1 preview decoding: black viewport and one repeated frame

Topaz Video 1.7.2 on Wine showed a black or frozen preview viewport for AV1 sources and the
same image in every thumbnail of the scrub strip, so Play looked broken. The cause was the
preview player's AV1 decoder, not the processing pipeline; this note records the diagnosis,
the DLL rebuild that fixes it ([`tools/rebuild-preview-dlls.sh`](../tools/rebuild-preview-dlls.sh))
and the verification.

Applies to the reference setup (Wine 11.22, prefix `~/Faugus/default`, app version 1.7.2)
and to any prefix built from the same vendor installer.

## Symptom

* The preview viewport stays black, or holds one frame no matter where the playhead is.
* Every tile in the scrub strip is the same picture.
* No AV1 frame ever decodes. The retained application logs all postdate the fix, so the
  exact pre-fix decoder-error lines are not preserved; a match on the strings in the check
  below means the defect has returned.
* Processing is fine: pressing Play still spawns the model's FF process, which writes
  `previews/<name>_<model>_<n>.mkv`, and the file decodes normally outside the app.

## Root cause

* The source in the report was AV1 (`ImTheBigBad.mkv`, 1920x1080 yuv420p, 24 fps); the
  viewport and the scrub strip both decode the source. The preview files the app writes
  after Play (`previews/ImTheBigBad_denoise_<n>.mkv`) are FFV1 yuv444p12le and decode fine
  either way.
* The embedded preview player is libmpv (`mpv-2.dll`), opened by `TUtils` with
  `hwdec=auto-safe` hardcoded.
* The vendor `avcodec-61.dll` ships **no libdav1d**, and FFmpeg 7.1's native AV1 decoder is
  hardware-only (d3d11va/dxva2/nvdec/cuda). Under Wine every one of those paths fails, so
  each AV1 frame fails to decode and mpv keeps showing the one frame it already had.

The player (`mpv.exe`, `mpv-2.dll`) plus the 61-series DLLs themselves are the only
consumers of the replaced files, while the export engine's `ffmpeg.exe` imports the
untouched 62-series set. Model inference is unaffected.

## Fix

Rebuild the six 61-series DLLs with a software AV1 decoder and zlib (zlib keeps the vendor's
PNG/APNG/EXR coverage), then deploy them over the app directory:

```bash
./tools/rebuild-preview-dlls.sh --download            # build into work/preview-dlls
./tools/rebuild-preview-dlls.sh --download --deploy   # build + install into the prefix
```

The script pins dav1d 1.5.0, zlib 1.3.1 and FFmpeg 7.1.5 (`release/7.1`), verifies the
source archives by sha256, cross-compiles with mingw-w64, and installs:

| file | note |
|---|---|
| `avcodec-61.dll`, `avutil-59.dll`, `avformat-61.dll` | rebuilt, `--enable-libdav1d --enable-zlib` |
| `avfilter-10.dll`, `swscale-8.dll`, `swresample-5.dll` | rebuilt with the same configuration |
| `libwinpthread-1.dll` | vendor runtime, redeployed (identical md5 before and after) |
| `avdevice-61.dll` | vendor file, left untouched |

Deployment refuses while a `Topaz Video.exe` process is running (override with `--force`),
backs the vendor DLLs up with `cp -n` to `work/preview-dlls/backup-vendor-61/` and prints
the deployed md5s. Rebuild paths, backups and logs all stay under `work/` (not tracked).

The final deployed set was: `avcodec-61.dll` `32d9a30f…`, `avutil-59.dll` `0f30ede1…`,
`avformat-61.dll` `27e00619…`, `avfilter-10.dll` `d58e5c0e…`, `swscale-8.dll` `adeb8ac3…`,
`swresample-5.dll` `ec3ac9d5…`, `libwinpthread-1.dll` `371c710c…`. Rebuilds on another
toolchain will differ; the point is the decoder set, not the hashes.

## Verification

* Decoder probe (`avcodec_find_decoder_by_name`) on the deployed `avcodec-61.dll`
  (`work/av1fix/evidence/new-decoders-final.txt`): `libdav1d`, `png`, `apng`, `exr`, `zlib`,
  h264, hevc, prores, ffv1, vp8, vp9, mjpeg, tiff, rawvideo and dca all present. The same
  probe on the vendor backup (`vendor-decoders-final.txt`) reports `libdav1d NO` and the
  same set otherwise.
* Standalone mpv with the app's DLLs selects `libdav1d` / "Using software decoding" and
  decodes three successive AV1 frames to three distinct images (md5 `a788f327…`,
  `3fb9456e…`, `afa7c870…`; the retained probe log runs with `--hwdec=no`). The
  application's own player, which sets `hwdec=auto-safe`, records `Video: av1 (libdav1d)`.
* In-app: the viewport shows a decoded AV1 frame at t=0, pixel-identical across two
  launches (MAE 0). After pressing Play it shows a different frame (MAE 10653.5, 16.3% of
  range; RMSE 19442); a screenshot 27 s later is identical to that one (the 2 s preview
  holds at its end).
* Scrub strip: adjacent tiles differ clearly — an independent recomputation on the zoomed
  strip crop gives per-channel MAD 56.4 / 55.3 / 52.2, the earlier pairwise measurement
  spans 46-93 — i.e. distinct frames, not a repeated one.
* Application logs after the fix contain zero occurrences of `Failed to get pixel format`,
  `hardware accelerated AV1` and `Get current frame error` (a regression check; the
  retained logs all postdate the fix).

Reproduce the log check after deploying:

```bash
L=$(ls -t "$HOME/Faugus/default/drive_c/users"/*/AppData/Roaming/'Topaz Labs LLC'/'Topaz Video'/logs/*.tzlog | head -1)
grep -c -E 'Failed to get pixel format|hardware accelerated AV1|Get current frame error' "$L"   # want 0
grep -E 'libdav1d' "$L"                                                                          # want a match
```

The three error strings are regression markers: no retained log contains them (every retained
log postdates the rebuild), so a match means the AV1 decode failure has returned.

## Caveats

* The vendor `avfilter-10.dll` is Topaz-patched (it imports `tvai.dll` and `z.dll`); the
  stock rebuild does not provide those custom filters. Nothing in the exercised preview path
  used them, but that is the one behavioural difference in the replacement set.
* `libvpx`/`libvpx-vp9` existed only in the vendor `avcodec-61.dll`; FFmpeg's native
  vp8/vp9 decoders are present in both builds, so VP8/VP9 playback still works.
* The export path (62-series DLLs) is untouched and was not exercised end-to-end with the
  new files; structurally it does not load any replaced DLL.
* In a headless kwin-mcp virtual session the Qt RHI surface can stop repainting after a
  layout change (Play, Ctrl+F, forward-to-out). That is the repaint quirk described at the
  top of `run-topaz.sh`, it predates this fix and is unrelated to decoding; a normal desktop
  session repaints when the window is exposed.
* The download step depends on the pinned archive URLs staying available; a changed branch
  archive fails the sha256 check loudly instead of building an unknown revision.

## Revert

With the application closed, force the vendor copies back over the rebuilt ones:

```bash
cp -f work/preview-dlls/backup-vendor-61/* "$HOME/Faugus/default/drive_c/Program Files/Topaz Labs LLC/Topaz Video/"
```

`cp -f` is required: `cp -n` would skip every file, because the rebuilt DLLs already occupy
the destination names. `libwinpthread-1.dll` is restored from its vendor copy too. The AV1
symptom returns; nothing else changes.

## Licensing

The rebuilt DLLs are FFmpeg 7.1.5 configured without `--enable-gpl` (LGPL-2.1-or-later),
dav1d (BSD-2-Clause) and zlib, with the mingw-w64 runtime. The repository ships the build
script, not the binaries; the DLLs live only in the local prefix.
